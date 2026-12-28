# go++, built with CMake: the library, the libraries of x/, drivers/ and
# compress/bzip2, protoc-gen-gopp and the unit test program, as jolt.build
# and build.jolt describe them. It is a third way to build go++, for those
# who have neither Jolt: the Jolt builds stay the reference.
#
#   cmake -S . -B build/cmake -G Ninja
#   cmake --build build/cmake
#   ctest --test-dir build/cmake --output-on-failure
#
# go++ is C++26 with static reflection, which needs GCC 16. Its dependencies
# (liburing, OpenSSL, zlib, and for the libraries that use them libzstd,
# liblz4, liblzma, libbz2, SQLite and libpq; googletest for the tests) are
# found on the machine (cmake/GoppSystemLibrary.cmake), never built.
#
# Without a CMAKE_BUILD_TYPE, the sources are compiled as build.jolt
# compiles them (-O2 -g: the tests of tracebacks need the line tables); with
# one, with CMake's flags for it instead.
#
# Options:
#   GOPP_STATIC       link programs fully statically (-static). On by
#                     default when the compiler targets musl or is MinGW's;
#                     otherwise they link libstdc++ and libgcc statically.
#   GOPP_BUILD_TESTS  build the test program gopp_tests and register it with
#                     CTest. On by default, off when go++ is a subdirectory
#                     of another project.
#   GOPP_INSTALL      install rules for the libraries, the headers and
#                     protoc-gen-gopp. Same default.
#   GOPP_TEST_FILTER  the googletest filter of the CTest test ("*")
#
# Another project uses go++ with add_subdirectory and links gopp::gopp and
# the libraries it needs, gopp::grpc, gopp::cmd and so on; the program
# protoc-gen-gopp is the target gopp::protoc-gen-gopp.
cmake_minimum_required(VERSION 3.25)
project(gopp LANGUAGES CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(GoppSystemLibrary)
include(GoppAddTest)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
  message(FATAL_ERROR
    "go++ needs GCC 16 or later, for C++26's static reflection "
    "(-freflection); the compiler is ${CMAKE_CXX_COMPILER_ID} "
    "${CMAKE_CXX_COMPILER_VERSION} (${CMAKE_CXX_COMPILER}).")
endif()
if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows|Darwin)$")
  message(WARNING "go++ has backends for Linux, Windows and macOS only; this is ${CMAKE_SYSTEM_NAME}.")
endif()

# musl supports fully static programs, glibc doesn't (NSS, iconv, dlopen);
# a static MinGW program needs only Windows' own DLLs.
execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -dumpmachine
  OUTPUT_VARIABLE gopp_machine OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
set(gopp_static_default OFF)
if(gopp_machine MATCHES "-musl" OR MINGW)
  set(gopp_static_default ON)
endif()

option(GOPP_STATIC "Link go++'s programs fully statically (-static)" ${gopp_static_default})
option(GOPP_BUILD_TESTS "Build go++'s test program and register it with CTest" ${PROJECT_IS_TOP_LEVEL})
option(GOPP_INSTALL "Install go++'s libraries, headers and protoc-gen-gopp" ${PROJECT_IS_TOP_LEVEL})
set(GOPP_TEST_FILTER "*" CACHE STRING "The googletest filter of the CTest test gopp_tests")

# A static link takes the static libraries where a directory has both.
if(GOPP_STATIC)
  set(CMAKE_FIND_LIBRARY_SUFFIXES "${CMAKE_STATIC_LIBRARY_SUFFIX}")
  set(OPENSSL_USE_STATIC_LIBS ON)
  set(ZLIB_USE_STATIC_LIBS ON)
endif()

# build.jolt's optimization and debug information, unless a build type
# chooses its own.
set(gopp_default_optimization "")
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(gopp_default_optimization -O2 -g)
endif()

# The settings of go++'s own code (preset gopp.cxx of jolt.build): C++26,
# warnings as errors (turn that off with --compile-no-warning-as-error).
# go++'s fiber switch doesn't keep a CET shadow stack, hence frame pointers
# and, for the library, -fcf-protection=none.
function(gopp_compile_settings target)
  target_compile_features(${target} PUBLIC cxx_std_26)
  set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF COMPILE_WARNING_AS_ERROR ON)
  target_compile_options(${target} PRIVATE
    -Wall -Wextra -pedantic -Wno-unused-parameter -fno-omit-frame-pointer
    ${gopp_default_optimization})
endfunction()

# A program of go++ (preset gopp.program): it carries its C++ runtime with
# it, and with GOPP_STATIC everything else too.
function(gopp_program target)
  gopp_compile_settings(${target})
  if(GOPP_STATIC)
    target_link_options(${target} PRIVATE -static)
  else()
    target_link_options(${target} PRIVATE -static-libstdc++ -static-libgcc)
  endif()
endfunction()

# Installed as go++'s Jolt artifacts are laid out: lib/libgopp.a and the
# other libraries beside it, their headers together in include/gopp/, and
# bin/protoc-gen-gopp.
function(gopp_install_library target include_dir)
  if(GOPP_INSTALL)
    install(TARGETS ${target} ARCHIVE DESTINATION lib)
    install(DIRECTORY "${include_dir}/" DESTINATION include
      FILES_MATCHING PATTERN "*.hpp")
  endif()
endfunction()

# ---------------------------------------------------------------------------
# The libraries of the machine.

find_package(Threads REQUIRED)
if(NOT APPLE)  # crypto and compress aren't ported to macOS yet
  gopp_system_library(gopp_sys_openssl REQUIRED
    PACKAGE OpenSSL TARGETS OpenSSL::SSL OpenSSL::Crypto
    PKG_CONFIG openssl
    LIBS ssl crypto HEADER openssl/ssl.h)
  gopp_system_library(gopp_sys_zlib REQUIRED
    PACKAGE ZLIB TARGETS ZLIB::ZLIB
    PKG_CONFIG zlib
    LIBS z HEADER zlib.h)
endif()
# libbacktrace, which go++'s tracebacks symbolize with: GCC's own, but on
# macOS, where GCC has none, the library itself. Without it tracebacks have
# no source lines there.
if(APPLE)
  find_path(GOPP_BACKTRACE_INCLUDE backtrace.h)
  find_library(GOPP_BACKTRACE_LIBRARY backtrace)
  mark_as_advanced(GOPP_BACKTRACE_INCLUDE GOPP_BACKTRACE_LIBRARY)
  if(GOPP_BACKTRACE_INCLUDE AND GOPP_BACKTRACE_LIBRARY)
    add_library(gopp_sys_backtrace INTERFACE)
    target_link_libraries(gopp_sys_backtrace INTERFACE "${GOPP_BACKTRACE_LIBRARY}")
  endif()
else()
  gopp_system_library(gopp_sys_backtrace REQUIRED LIBS stdc++exp)
endif()
if(WIN32)
  # The Win32 libraries go++ calls beyond kernel32, and those of a static
  # OpenSSL (rules/windows.rules).
  add_library(gopp_sys_win32 INTERFACE)
  target_link_libraries(gopp_sys_win32 INTERFACE
    synchronization ntdll winmm ws2_32 iphlpapi crypt32 gdi32)
elseif(NOT APPLE)
  gopp_system_library(gopp_sys_liburing REQUIRED
    PKG_CONFIG liburing
    LIBS uring HEADER liburing.h)
endif()
# The codecs of x/zstd, x/lz4, x/xz and compress/bzip2, and the databases
# of the drivers: a library whose codec or database isn't on the machine
# isn't built.
gopp_system_library(gopp_sys_zstd
  PKG_CONFIG libzstd
  LIBS zstd HEADER zstd.h)
gopp_system_library(gopp_sys_lz4
  PKG_CONFIG liblz4
  LIBS lz4 HEADER lz4frame.h)
gopp_system_library(gopp_sys_lzma
  PACKAGE LibLZMA TARGETS LibLZMA::LibLZMA
  PKG_CONFIG liblzma
  LIBS lzma HEADER lzma.h)
gopp_system_library(gopp_sys_bzip2
  PACKAGE BZip2 TARGETS BZip2::BZip2
  PKG_CONFIG bzip2
  LIBS bz2 HEADER bzlib.h)
gopp_system_library(gopp_sys_sqlite3
  PACKAGE SQLite3 TARGETS SQLite::SQLite3
  PKG_CONFIG sqlite3
  LIBS sqlite3 HEADER sqlite3.h)
if(NOT WIN32)
  gopp_system_library(gopp_sys_libpq
    PACKAGE PostgreSQL TARGETS PostgreSQL::PostgreSQL
    PKG_CONFIG libpq
    LIBS pq HEADER libpq-fe.h)
endif()

# ---------------------------------------------------------------------------
# go++ itself: the standard library's packages (task gopp).
#
# On Windows (docs/windows-port.md), the packages ported so far: the runtime
# with its Windows backends (*_windows.cpp), without Linux's (epoll,
# io_uring, signals), and the packages listed below. Elsewhere every source:
# a *_windows.cpp compiles to nothing there.

if(WIN32)
  file(GLOB gopp_sources CONFIGURE_DEPENDS src/runtime/*.cpp)
  list(FILTER gopp_sources EXCLUDE REGEX "/(netpoll|signal|uring|os_linux)\\.cpp$")
  file(GLOB gopp_ported CONFIGURE_DEPENDS src/crypto/*.cpp src/crypto/x509/*.cpp src/net/*.cpp)
  list(FILTER gopp_ported EXCLUDE REGEX "_(linux|unix)\\.cpp$")
  file(GLOB gopp_portable CONFIGURE_DEPENDS
    src/archive/*/*.cpp src/bufio/*.cpp src/database/sql/*.cpp
    src/bytes/*.cpp src/context/*.cpp src/encoding/*/*.cpp src/errors/*.cpp
    src/flag/*.cpp src/html/*.cpp src/html/template/*.cpp src/compress/*.cpp
    src/crypto/x509/pkix/*.cpp src/hash/*.cpp src/math/big/*.cpp
    src/mime/*.cpp src/mime/multipart/*.cpp src/net/http/*.cpp
    src/net/http/cgi/*.cpp src/internal/poll/fd_windows.cpp src/io/*.cpp
    src/io/fs/*.cpp src/log/*.cpp src/log/slog/*.cpp
    src/mime/quotedprintable/*.cpp src/net/netip/*.cpp src/net/smtp/*.cpp
    src/net/textproto/*.cpp src/os/dirfs.cpp src/os/env.cpp src/os/error.cpp
    src/os/exec.cpp src/os/exec/exec.cpp src/os/exec/lp_windows.cpp
    src/os/file.cpp src/os/path.cpp src/os/root.cpp src/os/tempfile.cpp
    src/os/*_windows.cpp src/os/signal/signal.cpp src/path/path.cpp
    src/path/filepath/filepath.cpp src/path/filepath/filepath_windows.cpp
    src/regexp/*.cpp src/sort/*.cpp src/strings/*.cpp src/sync/*.cpp
    src/syscall/at_windows.cpp src/syscall/exec_windows.cpp
    src/syscall/net_windows.cpp src/syscall/syscall_windows.cpp
    src/testing/fstest.cpp src/testing/iotest.cpp src/text/template/*.cpp
    src/text/template/parse/*.cpp src/time/*.cpp src/unicode/*.cpp)
  list(APPEND gopp_sources ${gopp_ported} ${gopp_portable})
elseif(APPLE)
  # macOS (docs/macos-port.md), milestones 1 to 3: the runtime with its
  # macOS backends (*_darwin.cpp, netpoll_kqueue.cpp), without Linux's
  # (epoll, io_uring, futexes), the packages that need nothing else of the
  # operating system, files and processes: syscall, os, os/exec, os/signal,
  # path/filepath, flag and log.
  file(GLOB gopp_sources CONFIGURE_DEPENDS src/runtime/*.cpp)
  list(FILTER gopp_sources EXCLUDE REGEX "/(netpoll|uring|os_linux)\\.cpp$")
  file(GLOB gopp_portable CONFIGURE_DEPENDS
    src/bufio/*.cpp src/bytes/*.cpp src/context/*.cpp src/encoding/*/*.cpp
    src/errors/*.cpp src/flag/*.cpp src/html/*.cpp src/internal/poll/fd.cpp
    src/io/*.cpp src/io/fs/*.cpp src/log/*.cpp src/log/slog/*.cpp
    src/mime/quotedprintable/*.cpp src/net/url.cpp src/os/dirfs.cpp src/os/env.cpp
    src/os/error.cpp src/os/exec.cpp src/os/file.cpp src/os/path.cpp
    src/os/root.cpp src/os/tempfile.cpp src/os/*_unix.cpp
    src/os/*_darwin.cpp
    src/os/exec/exec.cpp src/os/exec/lp_unix.cpp src/os/signal/signal.cpp
    src/path/path.cpp src/path/filepath/filepath.cpp
    src/path/filepath/filepath_unix.cpp
    src/regexp/*.cpp src/sort/*.cpp src/strings/*.cpp src/sync/*.cpp
    src/syscall/*_darwin.cpp src/syscall/syscall_unix.cpp src/testing/*.cpp
    src/text/template/*.cpp src/text/template/parse/*.cpp
    src/time/*.cpp src/unicode/*.cpp)
  list(APPEND gopp_sources ${gopp_portable})
else()
  file(GLOB_RECURSE gopp_sources CONFIGURE_DEPENDS src/*.cpp)
endif()

add_library(gopp STATIC ${gopp_sources})
add_library(gopp::gopp ALIAS gopp)
gopp_compile_settings(gopp)
# Whoever includes go++'s headers compiles with reflection.
target_compile_options(gopp PUBLIC -freflection)
if(NOT (APPLE AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64"))  # an option of x86's GCC
  target_compile_options(gopp PRIVATE -fcf-protection=none)
endif()
target_include_directories(gopp
  PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:include>"
  PRIVATE src)
target_link_libraries(gopp PUBLIC Threads::Threads)
if(TARGET gopp_sys_backtrace)
  target_link_libraries(gopp PUBLIC gopp_sys_backtrace)
  if(APPLE)
    target_compile_definitions(gopp PRIVATE GOPP_LIBBACKTRACE)
  endif()
else()
  message(STATUS "go++: tracebacks are without source lines: no libbacktrace")
endif()
if(NOT APPLE)
  target_link_libraries(gopp PUBLIC gopp_sys_openssl gopp_sys_zlib)
endif()
if(WIN32)
  target_link_libraries(gopp PUBLIC gopp_sys_win32)
elseif(NOT APPLE)
  target_link_libraries(gopp PUBLIC gopp_sys_liburing)
endif()
gopp_install_library(gopp include)

# ---------------------------------------------------------------------------
# The libraries beside it: ports of Go libraries outside the standard
# library (x/), the database drivers and compress/bzip2, each a library of
# its own, gopp_<name>, with the alias gopp::<name>.
#
#   gopp_package(<name> DIR <directory> [SOURCES <pattern>...] [DEPENDS <library>...])
#
# Its sources are <directory>/src/*.cpp unless SOURCES names other patterns
# in <directory>, its public headers <directory>/include, and it links gopp
# and DEPENDS. It isn't defined when one of DEPENDS is a library of the
# machine that wasn't found.
set(gopp_packages "")

function(gopp_package name)
  cmake_parse_arguments(PARSE_ARGV 1 P "" "DIR" "SOURCES;DEPENDS")
  foreach(dep IN LISTS P_DEPENDS)
    if(NOT TARGET ${dep})
      message(STATUS "go++: gopp::${name} isn't built: no ${dep}")
      return()
    endif()
  endforeach()
  if(NOT P_SOURCES)
    set(P_SOURCES src/*.cpp)
  endif()
  list(TRANSFORM P_SOURCES PREPEND "${P_DIR}/")
  file(GLOB sources CONFIGURE_DEPENDS ${P_SOURCES})
  add_library(gopp_${name} STATIC ${sources})
  add_library(gopp::${name} ALIAS gopp_${name})
  gopp_compile_settings(gopp_${name})
  target_include_directories(gopp_${name}
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/${P_DIR}/include>" "$<INSTALL_INTERFACE:include>"
    PRIVATE "${P_DIR}/src")
  target_link_libraries(gopp_${name} PUBLIC gopp ${P_DEPENDS})
  gopp_install_library(gopp_${name} "${P_DIR}/include")
  set(gopp_packages ${gopp_packages} gopp_${name} PARENT_SCOPE)
endfunction()

if(NOT APPLE)  # none is ported to macOS yet
gopp_package(protobuf DIR x/protobuf)
gopp_package(grpc     DIR x/grpc DEPENDS gopp_protobuf)
gopp_package(pflag    DIR x/pflag)
gopp_package(cmd      DIR x/cmd DEPENDS gopp_pflag)
gopp_package(jose     DIR x/jose)
gopp_package(oauth2   DIR x/oauth2)
gopp_package(oidc     DIR x/oidc DEPENDS gopp_jose gopp_oauth2)
gopp_package(vfs      DIR x/vfs)
gopp_package(yaml     DIR x/yaml)
gopp_package(zstd     DIR x/zstd DEPENDS gopp_sys_zstd)
gopp_package(lz4      DIR x/lz4 DEPENDS gopp_sys_lz4)
gopp_package(xz       DIR x/xz DEPENDS gopp_sys_lzma)
gopp_package(bzip2    DIR compress/bzip2 DEPENDS gopp_sys_bzip2)
gopp_package(sqlite3  DIR drivers/sqlite3 DEPENDS gopp_sys_sqlite3)
if(WIN32)
  # x/sys's windows package, x/term on the console's modes and x/fsnotify
  # on ReadDirectoryChangesW; x/pty and the PostgreSQL driver are Linux's.
  gopp_package(sys      DIR x/sys SOURCES src/*_windows.cpp)
  gopp_package(term     DIR x/term SOURCES src/term_windows.cpp)
  gopp_package(fsnotify DIR x/fsnotify SOURCES src/fsnotify.cpp src/*_windows.cpp DEPENDS gopp_sys)
else()
  gopp_package(sys      DIR x/sys)
  gopp_package(term     DIR x/term DEPENDS gopp_sys)
  gopp_package(pty      DIR x/pty)
  gopp_package(fsnotify DIR x/fsnotify DEPENDS gopp_sys)
  gopp_package(postgres DIR drivers/postgres DEPENDS gopp_sys_libpq)
endif()
endif()  # NOT APPLE

# ---------------------------------------------------------------------------
# protoc-gen-gopp, the protoc plugin that generates go++ messages and gRPC
# services from .proto files:
#   protoc --plugin=protoc-gen-gopp=$<TARGET_FILE:gopp::protoc-gen-gopp> --gopp_out=grpc:<dir> ...

if(NOT APPLE)
file(GLOB protoc_gen_gopp_sources CONFIGURE_DEPENDS x/protobuf/cmd/protoc-gen-gopp/*.cpp)
add_executable(protoc-gen-gopp ${protoc_gen_gopp_sources})
add_executable(gopp::protoc-gen-gopp ALIAS protoc-gen-gopp)
gopp_program(protoc-gen-gopp)
target_link_libraries(protoc-gen-gopp PRIVATE gopp gopp_protobuf)
if(GOPP_INSTALL)
  install(TARGETS protoc-gen-gopp RUNTIME DESTINATION bin)
endif()
endif()  # NOT APPLE

# ---------------------------------------------------------------------------
# The unit tests: gopp_tests, which links every library above. Tests ported
# from Go's in-package tests include the internal headers, and the codecs'
# and archive's tests embed tests/testdata with #embed.

if(GOPP_BUILD_TESTS)
  enable_testing()
  gopp_system_library(gopp_sys_gtest REQUIRED
    PACKAGE GTest TARGETS GTest::gtest_main GTest::gtest
    PKG_CONFIG gtest_main
    LIBS gtest_main gtest HEADER gtest/gtest.h)

  if(WIN32)
    # The tests that run on Windows so far (task gopp.tests.windows).
    file(GLOB gopp_test_sources CONFIGURE_DEPENDS
      tests/chan_test.cpp tests/sync_time_test.cpp tests/go_strings_test.cpp
      tests/go_bytes_test.cpp tests/go_bytes_buffer_test.cpp
      tests/go_sort_test.cpp tests/go_slices_test.cpp tests/go_maps_test.cpp
      tests/go_cmp_test.cpp tests/go_unicode_test.cpp tests/go_utf8_test.cpp
      tests/go_regexp_test.cpp tests/go_regexp_exec_test.cpp
      tests/go_regexp_syntax_test.cpp tests/go_encoding_*_test.cpp
      tests/go_errors_test.cpp tests/go_sync_atomic_test.cpp
      tests/go_time_format_test.cpp tests/go_time_windows_test.cpp
      tests/go_container_test.cpp tests/go_path_test.cpp tests/go_html_test.cpp
      tests/go_text_template_parse_test.cpp tests/go_quotedprintable_test.cpp
      tests/go_testing_iotest_test.cpp tests/go_syscall_windows_test.cpp
      tests/go_os_test.cpp tests/go_os_path_test.cpp tests/go_os_env_test.cpp
      tests/go_os_dirfs_test.cpp tests/go_os_root_test.cpp
      tests/go_os_root_windows_test.cpp tests/go_os_windows_test.cpp
      tests/go_io_fs_test.cpp tests/go_filepath_windows_test.cpp
      tests/go_helper.cpp tests/go_os_exec_test.cpp
      tests/go_os_exec_windows_test.cpp tests/go_os_signal_windows_test.cpp
      tests/go_log_test.cpp tests/go_slog_test.cpp tests/go_flag_test.cpp
      tests/flag_test.cpp tests/go_text_template_exec_test.cpp
      tests/text_template_test.cpp tests/go_html_template_test.cpp
      tests/go_html_template_escape_test.cpp
      tests/go_html_template_escapers_test.cpp tests/html_template_test.cpp
      tests/go_crypto_test.cpp tests/net_test.cpp tests/go_net_test.cpp
      tests/go_netip_test.cpp tests/go_dnsmessage_test.cpp
      tests/go_net_dial_test.cpp tests/go_net_interface_test.cpp
      tests/go_net_dns_test.cpp tests/go_net_windows_test.cpp
      tests/go_textproto_test.cpp tests/go_net_smtp_test.cpp
      tests/go_compress_test.cpp tests/go_crypto_hash_test.cpp
      tests/go_crypto_pubkey_test.cpp tests/go_crypto_tls_test.cpp
      tests/tls_test.cpp tests/go_crypto_x509_test.cpp tests/x509_test.cpp
      tests/go_math_big_test.cpp tests/go_mime_test.cpp
      tests/go_multipart_test.cpp tests/go_net_http_clientserver_test.cpp
      tests/go_net_http_proxy_test.cpp tests/go_httpproxy_test.cpp
      tests/go_net_http_form_test.cpp tests/go_net_http_fs_test.cpp
      tests/go_net_http_gzip_test.cpp tests/go_net_http_mux_test.cpp
      tests/http_test.cpp tests/https_test.cpp tests/http2_test.cpp
      tests/go_http2_server_test.cpp tests/go_httputil_test.cpp
      tests/go_x_protowire_test.cpp tests/go_x_protobuf_test.cpp
      x/protobuf/testdata/*.cpp tests/go_x_grpc_test.cpp
      tests/go_x_grpc_util_test.cpp x/grpc/testdata/*.cpp
      tests/go_x_zstd_test.cpp tests/go_x_lz4_test.cpp tests/go_x_xz_test.cpp
      tests/go_compress_bzip2_test.cpp tests/go_archive_tar_test.cpp
      tests/go_archive_zip_test.cpp tests/go_x_term_windows_test.cpp
      tests/go_x_sys_windows_test.cpp tests/go_x_sys_windows_registry_test.cpp
      tests/go_x_pflag_test.cpp tests/go_x_cmd_test.cpp
      tests/go_database_sql_test.cpp tests/go_x_jose_jwk_test.cpp
      tests/go_x_jose_jws_test.cpp tests/go_x_jose_jwt_test.cpp
      tests/go_x_oauth2_test.cpp tests/go_x_oidc_test.cpp
      tests/go_x_vfs_test.cpp tests/go_x_vfs_memory_test.cpp
      tests/go_x_vfs_layers_test.cpp tests/go_x_yaml_*_test.cpp
      tests/go_x_fsnotify_test.cpp tests/go_sqlite3_test.cpp)
  elseif(APPLE)
    # The tests that run on macOS so far.
    file(GLOB gopp_test_sources CONFIGURE_DEPENDS
      tests/runtime_darwin_test.cpp
      tests/chan_test.cpp tests/sync_time_test.cpp tests/go_strings_test.cpp
      tests/go_bytes_test.cpp tests/go_bytes_buffer_test.cpp
      tests/go_sort_test.cpp tests/go_slices_test.cpp tests/go_maps_test.cpp
      tests/go_cmp_test.cpp tests/go_unicode_test.cpp tests/go_utf8_test.cpp
      tests/go_regexp_test.cpp tests/go_regexp_exec_test.cpp
      tests/go_regexp_syntax_test.cpp tests/go_encoding_*_test.cpp
      tests/go_errors_test.cpp tests/go_sync_atomic_test.cpp
      tests/go_time_format_test.cpp tests/go_time_zoneinfo_test.cpp
      tests/go_container_test.cpp tests/go_path_test.cpp tests/go_html_test.cpp
      tests/go_text_template_parse_test.cpp tests/go_quotedprintable_test.cpp
      tests/go_testing_iotest_test.cpp tests/go_testing_fstest_test.cpp
      tests/syscall_darwin_test.cpp
      tests/go_os_test.cpp tests/go_os_path_test.cpp tests/go_os_env_test.cpp
      tests/go_os_dirfs_test.cpp tests/go_os_root_test.cpp
      tests/go_os_file_test.cpp tests/go_os_error_test.cpp
      tests/go_os_pipe_test.cpp tests/go_io_fs_test.cpp
      tests/go_filepath_test.cpp tests/go_log_test.cpp tests/go_slog_test.cpp
      tests/go_flag_test.cpp tests/flag_test.cpp
      tests/go_helper.cpp tests/syscall_exec_darwin_test.cpp
      tests/go_os_proc_test.cpp tests/go_os_exec_test.cpp
      tests/go_os_signal_test.cpp tests/go_time_test.cpp
      tests/traceback_test.cpp)
  else()
    file(GLOB gopp_test_sources CONFIGURE_DEPENDS
      tests/*.cpp x/protobuf/testdata/*.cpp x/grpc/testdata/*.cpp)
  endif()
  # The tests of a library that isn't built.
  foreach(optional zstd:go_x_zstd_test lz4:go_x_lz4_test xz:go_x_xz_test
      bzip2:go_compress_bzip2_test sqlite3:go_sqlite3_test postgres:go_libpq_test)
    string(REPLACE ":" ";" optional "${optional}")
    list(GET optional 0 package)
    list(GET optional 1 test)
    if(NOT TARGET gopp_${package})
      list(FILTER gopp_test_sources EXCLUDE REGEX "/${test}\\.cpp$")
      if(NOT (WIN32 AND package STREQUAL "postgres"))
        message(STATUS "go++: gopp_tests is without tests/${test}.cpp: no gopp::${package}")
      endif()
    endif()
  endforeach()

  add_executable(gopp_tests ${gopp_test_sources})
  gopp_program(gopp_tests)
  # In this order: tests/go_sqlite3_test.cpp includes the driver's
  # "internal.hpp", a name x/jose and x/yaml have too.
  target_include_directories(gopp_tests PRIVATE
    src drivers/sqlite3/src drivers/postgres/src x/jose/src x/oauth2/src
    x/oidc/src x/protobuf/src x/protobuf/testdata x/grpc/src x/grpc/testdata
    x/cmd/src x/vfs/src x/sys/src x/term/src x/pty/src x/yaml/src
    x/fsnotify/src)
  target_link_libraries(gopp_tests PRIVATE ${gopp_packages} gopp gopp_sys_gtest)
  if(WIN32)
    # The tests run on the main thread, whose stack is 8 MiB on Linux;
    # MinGW's default is 2 MiB, too little for io/fs's deep Glob test.
    target_link_options(gopp_tests PRIVATE "-Wl,--stack,8388608")
  endif()

  if(APPLE)
    # The line numbers of tracebacks: Mach-O programs leave their debug
    # information in the object files, dsymutil collects it beside them.
    add_custom_command(TARGET gopp_tests POST_BUILD
      COMMAND dsymutil $<TARGET_FILE:gopp_tests> VERBATIM)
  endif()

  gopp_add_test(gopp_tests gopp_tests "--gtest_filter=${GOPP_TEST_FILTER}")
endif()
