// The testing/iotest package: checks of Readers, and Readers and Writers
// that misbehave on purpose.
//
//     if (auto err = iotest::TestReader(*f, content)) ADD_FAILURE() << err;
//     auto w = iotest::TruncateWriter(buf, 10 << 10);  // keeps the first 10 KiB
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/errors.hpp>
#include <gopp/io.hpp>

#include <span>
#endif

namespace gopp::iotest {

// iotest.TestReader: tests that reading from r returns the expected file
// content. It reads in small pieces, checks EOF, and where r is also an
// io::Seeker or io::ReaderAt, checks Seek and ReadAt; it returns the first
// misbehavior it finds.
error TestReader(io::Reader& r, std::span<const byte> content);

// iotest.TruncateWriter: a Writer that writes to w but stops silently
// after n bytes. Its Writes report all of p written, unless w fails.
ptr<io::Writer> TruncateWriter(ptr<io::Writer> w, int64 n);

}  // namespace gopp::iotest
