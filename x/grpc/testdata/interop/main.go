// Interop check for go++'s x/grpc: "server" serves testsvc.TestService on
// 127.0.0.1 (h2c) and prints its address; "client <addr>" calls a server
// and exits 1 on the first mismatch.
package main

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"time"

	"example.com/interop/testsvc"
	"google.golang.org/grpc"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/credentials/insecure"
	"google.golang.org/grpc/metadata"
	"google.golang.org/grpc/status"
)

type server struct {
	testsvc.UnimplementedTestServiceServer
}

func (server) UnaryCall(ctx context.Context, in *testsvc.SimpleRequest) (*testsvc.SimpleResponse, error) {
	if in.SleepMs > 0 {
		select {
		case <-ctx.Done():
			return nil, status.FromContextError(ctx.Err()).Err()
		case <-time.After(time.Duration(in.SleepMs) * time.Millisecond):
		}
	}
	if in.FailCode != 0 {
		return nil, status.Error(codes.Code(in.FailCode), in.FailMessage)
	}
	grpc.SetHeader(ctx, metadata.Pairs("x-header", "h1"))
	grpc.SetTrailer(ctx, metadata.Pairs("x-trailer", "t1", "x-trailer-bin", "\x00\xff"))
	out := &testsvc.SimpleResponse{Greeting: "hello " + in.Name}
	md, _ := metadata.FromIncomingContext(ctx)
	if v := md.Get("x-echo"); len(v) > 0 {
		out.Echo = v[0]
	}
	if v := md.Get("x-echo-bin"); len(v) > 0 {
		out.Echo += v[0]
	}
	out.Method, _ = grpc.Method(ctx)
	out.Payload = make([]byte, in.ResponseCount)
	return out, nil
}

func (server) StreamingOutputCall(in *testsvc.SimpleRequest, s grpc.ServerStreamingServer[testsvc.StreamingResponse]) error {
	for i := int32(0); i < in.ResponseCount; i++ {
		if err := s.Send(&testsvc.StreamingResponse{Value: i}); err != nil {
			return err
		}
	}
	if in.FailCode != 0 {
		return status.Error(codes.Code(in.FailCode), in.FailMessage)
	}
	return nil
}

func (server) StreamingInputCall(s grpc.ClientStreamingServer[testsvc.StreamingRequest, testsvc.StreamingResponse]) error {
	var sum int32
	for {
		m, err := s.Recv()
		if err == io.EOF {
			return s.SendAndClose(&testsvc.StreamingResponse{Value: sum})
		}
		if err != nil {
			return err
		}
		sum += m.Value
	}
}

func (server) FullDuplexCall(s grpc.BidiStreamingServer[testsvc.StreamingRequest, testsvc.StreamingResponse]) error {
	s.SendHeader(metadata.Pairs("x-bidi", "yes"))
	for {
		m, err := s.Recv()
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return err
		}
		if m.Value < 0 {
			return status.Error(codes.InvalidArgument, "negative")
		}
		if err := s.Send(&testsvc.StreamingResponse{Value: m.Value * 2}); err != nil {
			return err
		}
	}
}

func check(cond bool, f string, args ...any) {
	if !cond {
		fmt.Fprintf(os.Stderr, "FAIL: "+f+"\n", args...)
		os.Exit(1)
	}
}

func client(addr string) {
	cc, err := grpc.NewClient(addr, grpc.WithTransportCredentials(insecure.NewCredentials()))
	check(err == nil, "NewClient: %v", err)
	defer cc.Close()
	c := testsvc.NewTestServiceClient(cc)
	bg := context.Background()

	// Unary, with metadata both ways.
	ctx := metadata.AppendToOutgoingContext(bg, "x-echo", "e1", "x-echo-bin", "\x01\x00")
	var header, trailer metadata.MD
	res, err := c.UnaryCall(ctx, &testsvc.SimpleRequest{Name: "go", ResponseCount: 70000}, grpc.Header(&header), grpc.Trailer(&trailer))
	check(err == nil, "UnaryCall: %v", err)
	check(res.Greeting == "hello go", "greeting %q", res.Greeting)
	check(res.Echo == "e1\x01\x00", "echo %q", res.Echo)
	check(res.Method == "/gopp.testsvc.TestService/UnaryCall", "method %q", res.Method)
	check(len(res.Payload) == 70000, "payload %d", len(res.Payload))
	check(len(header.Get("x-header")) == 1 && header.Get("x-header")[0] == "h1", "header %v", header)
	check(len(trailer.Get("x-trailer")) == 1 && trailer.Get("x-trailer")[0] == "t1", "trailer %v", trailer)
	check(len(trailer.Get("x-trailer-bin")) == 1 && trailer.Get("x-trailer-bin")[0] == "\x00\xff", "trailer-bin %v", trailer)

	// Status.
	_, err = c.UnaryCall(bg, &testsvc.SimpleRequest{FailCode: int32(codes.NotFound), FailMessage: "no such thing: ünïcode\n100%"})
	st := status.Convert(err)
	check(st.Code() == codes.NotFound && st.Message() == "no such thing: ünïcode\n100%", "status %v", err)

	// Deadline.
	dctx, cancel := context.WithTimeout(bg, 100*time.Millisecond)
	_, err = c.UnaryCall(dctx, &testsvc.SimpleRequest{SleepMs: 5000})
	cancel()
	check(status.Code(err) == codes.DeadlineExceeded, "deadline: %v", err)

	// Unknown method.
	err = cc.Invoke(bg, "/gopp.testsvc.TestService/Nope", &testsvc.SimpleRequest{}, &testsvc.SimpleResponse{})
	check(status.Code(err) == codes.Unimplemented, "unknown method: %v", err)

	// Server streaming, ending with an error.
	ss, err := c.StreamingOutputCall(bg, &testsvc.SimpleRequest{ResponseCount: 3, FailCode: int32(codes.DataLoss), FailMessage: "lost"})
	check(err == nil, "StreamingOutputCall: %v", err)
	for i := int32(0); i < 3; i++ {
		m, err := ss.Recv()
		check(err == nil && m.Value == i, "stream recv %d: %v %v", i, m, err)
	}
	_, err = ss.Recv()
	check(status.Code(err) == codes.DataLoss, "stream end: %v", err)

	// Client streaming.
	cs, err := c.StreamingInputCall(bg)
	check(err == nil, "StreamingInputCall: %v", err)
	for _, v := range []int32{1, 2, 3, 4} {
		check(cs.Send(&testsvc.StreamingRequest{Value: v}) == nil, "send")
	}
	sum, err := cs.CloseAndRecv()
	check(err == nil && sum.Value == 10, "sum %v %v", sum, err)

	// Bidi, full duplex.
	bs, err := c.FullDuplexCall(bg)
	check(err == nil, "FullDuplexCall: %v", err)
	for v := int32(1); v <= 3; v++ {
		check(bs.Send(&testsvc.StreamingRequest{Value: v}) == nil, "bidi send")
		m, err := bs.Recv()
		check(err == nil && m.Value == 2*v, "bidi recv %v %v", m, err)
	}
	h, err := bs.Header()
	check(err == nil && len(h.Get("x-bidi")) == 1, "bidi header %v %v", h, err)
	bs.CloseSend()
	_, err = bs.Recv()
	check(errors.Is(err, io.EOF), "bidi end: %v", err)
	fmt.Println("OK")
}

func main() {
	switch os.Args[1] {
	case "server":
		lis, err := net.Listen("tcp", "127.0.0.1:0")
		if err != nil {
			panic(err)
		}
		s := grpc.NewServer()
		testsvc.RegisterTestServiceServer(s, server{})
		fmt.Println(lis.Addr().String())
		go s.Serve(lis)
		// Until stdin closes.
		bufio.NewReader(os.Stdin).ReadString('\n')
		s.Stop()
	case "client":
		client(os.Args[2])
	}
}
