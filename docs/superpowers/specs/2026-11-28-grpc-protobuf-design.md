# gRPC and protobuf

## Intent

Jolt's client, scheduler, workers and shared cache talk gRPC (Jolt's
ADR-0010): HTTP/2 over TLS with protobuf messages, unary calls and
bidirectional streams, bearer tokens as metadata. go++ has HTTP/2 (server
and transport, with trailers) and TLS, but no protobuf or gRPC. This spec
adds both as ports of the Go libraries, under `x/`, so that go++ services
speak gRPC with the same API Go services use.

1. `x/protobuf`, after google.golang.org/protobuf v1.36.12:
   `encoding/protowire`, a small `proto` API, and `protoc-gen-gopp`, a
   protoc plugin that generates go++ message types and service stubs.
2. `x/grpc`, after google.golang.org/grpc v1.83.2: `codes`, `status`,
   `metadata`, `credentials`, the server and the client.

## Goals

- Go's names and semantics: `grpc::NewServer`, `s->RegisterService`,
  `grpc::NewClient`, `cc->Invoke`, `status::Error(codes::NotFound, ...)`,
  `metadata::FromIncomingContext`. Generated code reads like
  protoc-gen-go's and protoc-gen-go-grpc's output.
- Wire compatibility with grpc-go: a go++ client calls a grpc-go server and
  the reverse (the gRPC over HTTP/2 protocol: length-prefixed messages,
  `grpc-status` and `grpc-message` trailers, `grpc-timeout`, metadata
  headers, `-bin` metadata in base64).
- Tests ported from upstream where they test what's ported
  (`protowire`'s wire_test.go, grpc-go's transport encoding, status and
  metadata tests), and end-to-end tests of every kind of call.

## Non-goals (could come later)

- protobuf's reflection runtime (`protoreflect`, `dynamicpb`, `protojson`,
  `prototext`, `anypb`): generated messages marshal themselves.
- Name resolution, load balancing and service config: a target is
  `host:port` or `dns:///host:port`, dialed directly.
- Compression, retries, keepalive pings, channelz, xDS, health and
  reflection services.
- proto2 extensions and groups.

## Anti-goals

- **A second runtime.** No gRPC C++ library, no threads of its own: every
  wait parks a fiber.
- **Buffering a whole stream.** Messages are read and written one at a
  time.

## Approaches

- **The server as grpc-go's `ServeHTTP` transport (chosen).** grpc-go can
  serve through net/http's HTTP/2 server (`internal/transport/
  handler_server.go`); go++'s net/http already has that server. The client
  is the mirror image on net/http's HTTP/2 `Transport`: a request whose
  body is a pipe, read while the response streams. grpc-go's own HTTP/2
  client transport is far larger and duplicates what go++ has.
- *Port grpc-go's own HTTP/2 transport.* Faster in Go, but it duplicates
  net/http's HTTP/2 and is several times the code. Rejected.
- **Generated messages that marshal themselves (chosen).** protoc-gen-go
  emits descriptors for a reflection runtime; protoc-gen-gopp emits
  `MarshalAppend` and `Unmarshal` methods, which need no runtime beyond
  `protowire`.

## Decided

- `proto::Message` is an interface with `MarshalAppend`, `Unmarshal` and
  `Reset`; `proto::Marshal` and `proto::Unmarshal` call them. Unknown
  fields are kept and written back, as Go does.
- Message fields: scalars, `string`, `bytes`, enums (an `enum class` with
  the proto names), messages (held by `gopp::ptr`, null when unset),
  `repeated` (packed for scalars), `map<K, V>` (`std::map`), proto3
  `optional` (`std::optional`) and `oneof` (one `std::optional` per member,
  at most one set, as Go's interface field allows).
- Field names are protoc-gen-go's: GoCamelCase, with protogen's conflict
  resolution (underscores appended until the name collides with neither a
  method of Go's messages, `Reset`, `String`, ..., nor another field's
  name or getter). go++ adds the methods it generates (`MarshalAppend`,
  `Size`, `UnmarshalMerge`, `FullName`) and the struct's own name to the
  names taken, so a field `size` is `Size_` where Go's is `Size`.
- protoc-gen-gopp is a go++ program; it reads `CodeGeneratorRequest` with
  decoders it generates for `descriptor.proto` and `plugin.proto`, written
  by hand once to bootstrap. It writes `<name>.pb.hpp`/`.pb.cpp`, and with
  services, `<name>_grpc.pb.hpp`/`.cpp`.
- A server is a `http::Handler`; `Serve(listener)` runs an `http::Server`
  with HTTP/2 over the listener, with TLS when its credentials are TLS
  credentials, and unencrypted HTTP/2 otherwise.
- A call's client stream is a request of `http::Transport` with
  `Protocols` HTTP/2 only (h2c without TLS), whose body is an `io::Pipe`
  that `SendMsg` writes frames into. `RoundTrip` runs on a fiber of its
  own, because a server may send the response header only with its first
  message; `Header` and `RecvMsg` wait for it. The status comes from the
  trailer, or from the header of a trailers-only response; a response that
  isn't gRPC's gets grpc-go's code for its HTTP status.
- net/http's HTTP/2 transport keeps watching the request's context after
  the response header, until the stream ends, as Go's does: a deadline or
  a cancel then ends a streaming call's body with the context's error,
  which the client reports as `codes::DeadlineExceeded` or
  `codes::Canceled`.
- The end-to-end tests (`tests/go_x_grpc_test.cpp`) use go++'s own
  `x/grpc/testdata/testsvc.proto`, modeled on grpc-go's interop
  `TestService`, rather than porting `test/end2end_test.go`, which runs
  on grpc-go's internal test framework. Wire compatibility is checked
  against grpc-go itself, both ways, by a test that runs only when
  `GOPP_GRPC_INTEROP` names the Go program of `x/grpc/testdata/interop`,
  which serves and calls the same service; Jolt doesn't build it, as it
  needs Go and grpc-go's module.
