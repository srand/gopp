// Ported from Go 1.27.3's path/filepath/path_test.go, match_test.go and
// path_windows_test.go: filepath's tests as they run on Windows, with
// Go's Windows tables (wincleantests, winjointests, volumenametests,
// ...) and the Unix tables made to work there as Go does. go_filepath_
// test.cpp has the Linux ones. Left out: the allocation counts of
// TestClean, TestWinSplitListTestsAreValid (it runs cmd.exe), TestToNorm
// (it replaces filepath's normBase), TestUNC (it needs the administrative
// share \\localhost\c$), the junction tests (mklink /J), the 8.3 name
// tests (fsutil) and TestNTNamespaceSymlink (mklink /D on a volume GUID).
#if defined(_WIN32)

#include <gopp/os.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>

#include "go_os_test_util.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace filepath_windows_test {

using namespace gopp;
using namespace std::literals;
using os_test::Chdir;
using os_test::TempDir;

struct PathTest {
    std::string path, result;
};
struct IsLocalTest {
    std::string path;
    bool isLocal;
};
struct LocalizeTest {
    std::string path, want;
};
struct SplitListTest {
    std::string list;
    std::vector<std::string> result;
};
struct SplitTest {
    std::string path, dir, file;
};
struct JoinTest {
    std::vector<std::string> elem;
    std::string path;
};
struct ExtTest {
    std::string path, ext;
};
struct IsAbsTest {
    std::string path;
    bool isAbs;
};
struct RelTests {
    std::string root, path, want;
};
struct VolumeNameTest {
    std::string path, vol;
};

const std::vector<PathTest> cleantests = {
    // Already clean
    {"abc"s, "abc"s},
    {"abc/def"s, "abc/def"s},
    {"a/b/c"s, "a/b/c"s},
    {"."s, "."s},
    {".."s, ".."s},
    {"../.."s, "../.."s},
    {"../../abc"s, "../../abc"s},
    {"/abc"s, "/abc"s},
    {"/"s, "/"s},

    // Empty is current dir
    {""s, "."s},

    // Remove trailing slash
    {"abc/"s, "abc"s},
    {"abc/def/"s, "abc/def"s},
    {"a/b/c/"s, "a/b/c"s},
    {"./"s, "."s},
    {"../"s, ".."s},
    {"../../"s, "../.."s},
    {"/abc/"s, "/abc"s},

    // Remove doubled slash
    {"abc//def//ghi"s, "abc/def/ghi"s},
    {"abc//"s, "abc"s},

    // Remove . elements
    {"abc/./def"s, "abc/def"s},
    {"/./abc/def"s, "/abc/def"s},
    {"abc/."s, "abc"s},

    // Remove .. elements
    {"abc/def/ghi/../jkl"s, "abc/def/jkl"s},
    {"abc/def/../ghi/../jkl"s, "abc/jkl"s},
    {"abc/def/.."s, "abc"s},
    {"abc/def/../.."s, "."s},
    {"/abc/def/../.."s, "/"s},
    {"abc/def/../../.."s, ".."s},
    {"/abc/def/../../.."s, "/"s},
    {"abc/def/../../../ghi/jkl/../../../mno"s, "../../mno"s},
    {"/../abc"s, "/abc"s},
    {"a/../b:/../../c"s, R"(../c)"s},

    // Combinations
    {"abc/./../def"s, "def"s},
    {"abc//./../def"s, "def"s},
    {"abc/../../././../def"s, "../../def"s},
};

const std::vector<PathTest> wincleantests = {
    {R"(c:)"s, R"(c:.)"s},
    {R"(c:\)"s, R"(c:\)"s},
    {R"(c:\abc)"s, R"(c:\abc)"s},
    {R"(c:abc\..\..\.\.\..\def)"s, R"(c:..\..\def)"s},
    {R"(c:\abc\def\..\..)"s, R"(c:\)"s},
    {R"(c:\..\abc)"s, R"(c:\abc)"s},
    {R"(c:..\abc)"s, R"(c:..\abc)"s},
    {R"(c:\b:\..\..\..\d)"s, R"(c:\d)"s},
    {R"(\)"s, R"(\)"s},
    {R"(/)"s, R"(\)"s},
    {R"(\\i\..\c$)"s, R"(\c$)"s},
    {R"(\\i\..\i\c$)"s, R"(\i\c$)"s},
    {R"(\\i\..\I\c$)"s, R"(\I\c$)"s},
    {R"(\\..\..\a)"s, R"(\a)"s},
    {R"(//../../a)"s, R"(\a)"s},
    {R"(\\host\share\foo\..\bar)"s, R"(\\host\share\bar)"s},
    {R"(//host/share/foo/../baz)"s, R"(\\host\share\baz)"s},
    {R"(\\host\share\foo\..\..\..\..\bar)"s, R"(\\host\share\bar)"s},
    {R"(\\?\UNC\host\share\foo\..\..\..\..\bar)"s, R"(\\?\UNC\host\share\bar)"s},
    {R"(\??\UNC\host\share\foo\..\..\..\..\bar)"s, R"(\??\UNC\host\share\bar)"s},
    {R"(\\.\C:\a\..\..\..\..\bar)"s, R"(\\.\C:\bar)"s},
    {R"(\\.\C:\\\\a)"s, R"(\\.\C:\a)"s},
    {R"(\\a\b\..\c)"s, R"(\\a\b\c)"s},
    {R"(\\a\b)"s, R"(\\a\b)"s},
    {R"(.\c:)"s, R"(.\c:)"s},
    {R"(.\c:\foo)"s, R"(.\c:\foo)"s},
    {R"(.\c:foo)"s, R"(.\c:foo)"s},
    {R"(//abc)"s, R"(\\abc)"s},
    {R"(///abc)"s, R"(\\\abc)"s},
    {R"(//abc//)"s, R"(\\abc\\)"s},
    {R"(\\?\C:\)"s, R"(\\?\C:\)"s},
    {R"(\\?\C:\a)"s, R"(\\?\C:\a)"s},

    // Don't allow cleaning to move an element with a colon to the start of the path.
    {R"(a/../c:)"s, R"(.\c:)"s},
    {R"(a\..\c:)"s, R"(.\c:)"s},
    {R"(a/../c:/a)"s, R"(.\c:\a)"s},
    {R"(a/../../c:)"s, R"(..\c:)"s},
    {R"(foo:bar)"s, R"(foo:bar)"s},

    // Don't allow cleaning to create a Root Local Device path like \??\a.
    {R"(/a/../??/a)"s, R"(\.\??\a)"s},
};

const std::vector<IsLocalTest> islocaltests = {
    {""s, false},
    {"."s, true},
    {".."s, false},
    {"../a"s, false},
    {"/"s, false},
    {"/a"s, false},
    {"/a/../.."s, false},
    {"a"s, true},
    {"a/../a"s, true},
    {"a/"s, true},
    {"a/."s, true},
    {"a/./b/./c"s, true},
    {R"(a/../b:/../../c)"s, false},
};

const std::vector<IsLocalTest> winislocaltests = {
    {"NUL"s, false},
    {"nul"s, false},
    {"nul "s, false},
    {"nul."s, false},
    {"a/nul:"s, false},
    {"a/nul : a"s, false},
    {"com0"s, true},
    {"com1"s, false},
    {"com2"s, false},
    {"com3"s, false},
    {"com4"s, false},
    {"com5"s, false},
    {"com6"s, false},
    {"com7"s, false},
    {"com8"s, false},
    {"com9"s, false},
    {"com¹"s, false},
    {"com²"s, false},
    {"com³"s, false},
    {"com¹ : a"s, false},
    {"cOm1"s, false},
    {"lpt1"s, false},
    {"LPT1"s, false},
    {"lpt³"s, false},
    {"./nul"s, false},
    {R"(\)"s, false},
    {R"(\a)"s, false},
    {R"(C:)"s, false},
    {R"(C:\a)"s, false},
    {R"(..\a)"s, false},
    {R"(a/../c:)"s, false},
    {R"(CONIN$)"s, false},
    {R"(conin$)"s, false},
    {R"(CONOUT$)"s, false},
    {R"(conout$)"s, false},
    {R"(dollar$)"s, true}, // not a special file name
};

const std::vector<LocalizeTest> localizetests = {
    {""s, ""s},
    {"."s, "."s},
    {".."s, ""s},
    {"a/.."s, ""s},
    {"/"s, ""s},
    {"/a"s, ""s},
    {"a\xff" "b"s, ""s},
    {"a/"s, ""s},
    {"a/./b"s, ""s},
    {"\x00"s, ""s},
    {"a"s, "a"s},
    {"a/b/c"s, "a/b/c"s},
};

const std::vector<LocalizeTest> winlocalizetests = {
    {"#a"s, "#a"s},
    {"c:"s, ""s},
    {R"(a\b)"s, ""s},
    {R"(a:b)"s, ""s},
    {R"(a/b:c)"s, ""s},
    {R"(NUL)"s, ""s},
    {R"(a/NUL)"s, ""s},
    {R"(./com1)"s, ""s},
    {R"(a/nul/b)"s, ""s},
};

const std::vector<SplitListTest> splitlisttests = {
    {""s, std::vector<std::string>{}},
    {"a;b"s, std::vector<std::string>{"a"s, "b"s}},
    {";a;b"s, std::vector<std::string>{""s, "a"s, "b"s}},
};

const std::vector<SplitListTest> winsplitlisttests = {
    // quoted
    {R"("a")"s, std::vector<std::string>{R"(a)"s}},

    // semicolon
    {R"(";")"s, std::vector<std::string>{R"(;)"s}},
    {R"("a;b")"s, std::vector<std::string>{R"(a;b)"s}},
    {R"(";";)"s, std::vector<std::string>{R"(;)"s, R"()"s}},
    {R"(;";")"s, std::vector<std::string>{R"()"s, R"(;)"s}},

    // partially quoted
    {R"(a";"b)"s, std::vector<std::string>{R"(a;b)"s}},
    {R"(a; ""b)"s, std::vector<std::string>{R"(a)"s, R"( b)"s}},
    {R"("a;b)"s, std::vector<std::string>{R"(a;b)"s}},
    {R"(""a;b)"s, std::vector<std::string>{R"(a)"s, R"(b)"s}},
    {R"("""a;b)"s, std::vector<std::string>{R"(a;b)"s}},
    {R"(""""a;b)"s, std::vector<std::string>{R"(a)"s, R"(b)"s}},
    {R"(a";b)"s, std::vector<std::string>{R"(a;b)"s}},
    {R"(a;b";c)"s, std::vector<std::string>{R"(a)"s, R"(b;c)"s}},
    {R"("a";b";c)"s, std::vector<std::string>{R"(a)"s, R"(b;c)"s}},
};

const std::vector<SplitTest> unixsplittests = {
    {"a/b"s, "a/"s, "b"s},
    {"a/b/"s, "a/b/"s, ""s},
    {"a/"s, "a/"s, ""s},
    {"a"s, ""s, "a"s},
    {"/"s, "/"s, ""s},
};

const std::vector<SplitTest> winsplittests = {
    {R"(c:)"s, R"(c:)"s, R"()"s},
    {R"(c:/)"s, R"(c:/)"s, R"()"s},
    {R"(c:/foo)"s, R"(c:/)"s, R"(foo)"s},
    {R"(c:/foo/bar)"s, R"(c:/foo/)"s, R"(bar)"s},
    {R"(//host/share)"s, R"(//host/share)"s, R"()"s},
    {R"(//host/share/)"s, R"(//host/share/)"s, R"()"s},
    {R"(//host/share/foo)"s, R"(//host/share/)"s, R"(foo)"s},
    {R"(\\host\share)"s, R"(\\host\share)"s, R"()"s},
    {R"(\\host\share\)"s, R"(\\host\share\)"s, R"()"s},
    {R"(\\host\share\foo)"s, R"(\\host\share\)"s, R"(foo)"s},
};

const std::vector<JoinTest> jointests = {
    // zero parameters
    {std::vector<std::string>{}, ""s},

    // one parameter
    {std::vector<std::string>{""s}, ""s},
    {std::vector<std::string>{"/"s}, "/"s},
    {std::vector<std::string>{"a"s}, "a"s},

    // two parameters
    {std::vector<std::string>{"a"s, "b"s}, "a/b"s},
    {std::vector<std::string>{"a"s, ""s}, "a"s},
    {std::vector<std::string>{""s, "b"s}, "b"s},
    {std::vector<std::string>{"/"s, "a"s}, "/a"s},
    {std::vector<std::string>{"/"s, "a/b"s}, "/a/b"s},
    {std::vector<std::string>{"/"s, ""s}, "/"s},
    {std::vector<std::string>{"/a"s, "b"s}, "/a/b"s},
    {std::vector<std::string>{"a"s, "/b"s}, "a/b"s},
    {std::vector<std::string>{"/a"s, "/b"s}, "/a/b"s},
    {std::vector<std::string>{"a/"s, "b"s}, "a/b"s},
    {std::vector<std::string>{"a/"s, ""s}, "a"s},
    {std::vector<std::string>{""s, ""s}, ""s},

    // three parameters
    {std::vector<std::string>{"/"s, "a"s, "b"s}, "/a/b"s},
};

const std::vector<JoinTest> winjointests = {
    {std::vector<std::string>{R"(directory)"s, R"(file)"s}, R"(directory\file)"s},
    {std::vector<std::string>{R"(C:\Windows\)"s, R"(System32)"s}, R"(C:\Windows\System32)"s},
    {std::vector<std::string>{R"(C:\Windows\)"s, R"()"s}, R"(C:\Windows)"s},
    {std::vector<std::string>{R"(C:\)"s, R"(Windows)"s}, R"(C:\Windows)"s},
    {std::vector<std::string>{R"(C:)"s, R"(a)"s}, R"(C:a)"s},
    {std::vector<std::string>{R"(C:)"s, R"(a\b)"s}, R"(C:a\b)"s},
    {std::vector<std::string>{R"(C:)"s, R"(a)"s, R"(b)"s}, R"(C:a\b)"s},
    {std::vector<std::string>{R"(C:)"s, R"()"s, R"(b)"s}, R"(C:b)"s},
    {std::vector<std::string>{R"(C:)"s, R"()"s, R"()"s, R"(b)"s}, R"(C:b)"s},
    {std::vector<std::string>{R"(C:)"s, R"()"s}, R"(C:.)"s},
    {std::vector<std::string>{R"(C:)"s, R"()"s, R"()"s}, R"(C:.)"s},
    {std::vector<std::string>{R"(C:)"s, R"(\a)"s}, R"(C:\a)"s},
    {std::vector<std::string>{R"(C:)"s, R"()"s, R"(\a)"s}, R"(C:\a)"s},
    {std::vector<std::string>{R"(C:.)"s, R"(a)"s}, R"(C:a)"s},
    {std::vector<std::string>{R"(C:a)"s, R"(b)"s}, R"(C:a\b)"s},
    {std::vector<std::string>{R"(C:a)"s, R"(b)"s, R"(d)"s}, R"(C:a\b\d)"s},
    {std::vector<std::string>{R"(\\host\share)"s, R"(foo)"s}, R"(\\host\share\foo)"s},
    {std::vector<std::string>{R"(\\host\share\foo)"s}, R"(\\host\share\foo)"s},
    {std::vector<std::string>{R"(//host/share)"s, R"(foo/bar)"s}, R"(\\host\share\foo\bar)"s},
    {std::vector<std::string>{R"(\)"s}, R"(\)"s},
    {std::vector<std::string>{R"(\)"s, R"()"s}, R"(\)"s},
    {std::vector<std::string>{R"(\)"s, R"(a)"s}, R"(\a)"s},
    {std::vector<std::string>{R"(\\)"s, R"(a)"s}, R"(\\a)"s},
    {std::vector<std::string>{R"(\)"s, R"(a)"s, R"(b)"s}, R"(\a\b)"s},
    {std::vector<std::string>{R"(\\)"s, R"(a)"s, R"(b)"s}, R"(\\a\b)"s},
    {std::vector<std::string>{R"(\)"s, R"(\\a\b)"s, R"(c)"s}, R"(\a\b\c)"s},
    {std::vector<std::string>{R"(\\a)"s, R"(b)"s, R"(c)"s}, R"(\\a\b\c)"s},
    {std::vector<std::string>{R"(\\a\)"s, R"(b)"s, R"(c)"s}, R"(\\a\b\c)"s},
    {std::vector<std::string>{R"(//)"s, R"(a)"s}, R"(\\a)"s},
    {std::vector<std::string>{R"(a:\b\c)"s, R"(x\..\y:\..\..\z)"s}, R"(a:\b\z)"s},
    {std::vector<std::string>{R"(\)"s, R"(??\a)"s}, R"(\.\??\a)"s},
};

const std::vector<ExtTest> exttests = {
    {"path.go"s, ".go"s},
    {"path.pb.go"s, ".go"s},
    {"a.dir/b"s, ""s},
    {"a.dir/b.go"s, ".go"s},
    {"a.dir/"s, ""s},
};

const std::vector<PathTest> basetests = {
    {""s, "."s},
    {"."s, "."s},
    {"/."s, "."s},
    {"/"s, "/"s},
    {"////"s, "/"s},
    {"x/"s, "x"s},
    {"abc"s, "abc"s},
    {"abc/def"s, "def"s},
    {"a/b/.x"s, ".x"s},
    {"a/b/c."s, "c."s},
    {"a/b/c.x"s, "c.x"s},
};

const std::vector<PathTest> winbasetests = {
    {R"(c:\)"s, R"(\)"s},
    {R"(c:.)"s, R"(.)"s},
    {R"(c:\a\b)"s, R"(b)"s},
    {R"(c:a\b)"s, R"(b)"s},
    {R"(c:a\b\c)"s, R"(c)"s},
    {R"(\\host\share\)"s, R"(\)"s},
    {R"(\\host\share\a)"s, R"(a)"s},
    {R"(\\host\share\a\b)"s, R"(b)"s},
};

const std::vector<PathTest> dirtests = {
    {""s, "."s},
    {"."s, "."s},
    {"/."s, "/"s},
    {"/"s, "/"s},
    {"/foo"s, "/"s},
    {"x/"s, "x"s},
    {"abc"s, "."s},
    {"abc/def"s, "abc"s},
    {"a/b/.x"s, "a/b"s},
    {"a/b/c."s, "a/b"s},
    {"a/b/c.x"s, "a/b"s},
};

const std::vector<PathTest> windirtests = {
    {R"(c:\)"s, R"(c:\)"s},
    {R"(c:.)"s, R"(c:.)"s},
    {R"(c:\a\b)"s, R"(c:\a)"s},
    {R"(c:a\b)"s, R"(c:a)"s},
    {R"(c:a\b\c)"s, R"(c:a\b)"s},
    {R"(\\host\share)"s, R"(\\host\share)"s},
    {R"(\\host\share\)"s, R"(\\host\share\)"s},
    {R"(\\host\share\a)"s, R"(\\host\share\)"s},
    {R"(\\host\share\a\b)"s, R"(\\host\share\a)"s},
    {R"(\\\\)"s, R"(\\\\)"s},
};

const std::vector<IsAbsTest> isabstests = {
    {""s, false},
    {"/"s, true},
    {"/usr/bin/gcc"s, true},
    {".."s, false},
    {"/a/../bb"s, true},
    {"."s, false},
    {"./"s, false},
    {"lala"s, false},
};

const std::vector<IsAbsTest> winisabstests = {
    {R"(C:\)"s, true},
    {R"(c\)"s, false},
    {R"(c::)"s, false},
    {R"(c:)"s, false},
    {R"(/)"s, false},
    {R"(\)"s, false},
    {R"(\Windows)"s, false},
    {R"(c:a\b)"s, false},
    {R"(c:\a\b)"s, true},
    {R"(c:/a/b)"s, true},
    {R"(\\host\share)"s, true},
    {R"(\\host\share\)"s, true},
    {R"(\\host\share\foo)"s, true},
    {R"(//host/share/foo/bar)"s, true},
    {R"(\\..\..\a)"s, false},
    {R"(//../../a)"s, false},
    {R"(\\i\..\c$)"s, false},
    {R"(//?/../x)"s, false},
    {R"(//./../x)"s, false},
    {R"(\\?\a\b\c)"s, true},
    {R"(\??\a\b\c)"s, true},
};

const std::vector<RelTests> reltests = {
    {"a/b"s, "a/b"s, "."s},
    {"a/b/."s, "a/b"s, "."s},
    {"a/b"s, "a/b/."s, "."s},
    {"./a/b"s, "a/b"s, "."s},
    {"a/b"s, "./a/b"s, "."s},
    {"ab/cd"s, "ab/cde"s, "../cde"s},
    {"ab/cd"s, "ab/c"s, "../c"s},
    {"a/b"s, "a/b/c/d"s, "c/d"s},
    {"a/b"s, "a/b/../c"s, "../c"s},
    {"a/b/../c"s, "a/b"s, "../b"s},
    {"a/b/c"s, "a/c/d"s, "../../c/d"s},
    {"a/b"s, "c/d"s, "../../c/d"s},
    {"a/b/c/d"s, "a/b"s, "../.."s},
    {"a/b/c/d"s, "a/b/"s, "../.."s},
    {"a/b/c/d/"s, "a/b"s, "../.."s},
    {"a/b/c/d/"s, "a/b/"s, "../.."s},
    {"../../a/b"s, "../../a/b/c/d"s, "c/d"s},
    {"/a/b"s, "/a/b"s, "."s},
    {"/a/b/."s, "/a/b"s, "."s},
    {"/a/b"s, "/a/b/."s, "."s},
    {"/ab/cd"s, "/ab/cde"s, "../cde"s},
    {"/ab/cd"s, "/ab/c"s, "../c"s},
    {"/a/b"s, "/a/b/c/d"s, "c/d"s},
    {"/a/b"s, "/a/b/../c"s, "../c"s},
    {"/a/b/../c"s, "/a/b"s, "../b"s},
    {"/a/b/c"s, "/a/c/d"s, "../../c/d"s},
    {"/a/b"s, "/c/d"s, "../../c/d"s},
    {"/a/b/c/d"s, "/a/b"s, "../.."s},
    {"/a/b/c/d"s, "/a/b/"s, "../.."s},
    {"/a/b/c/d/"s, "/a/b"s, "../.."s},
    {"/a/b/c/d/"s, "/a/b/"s, "../.."s},
    {"/../../a/b"s, "/../../a/b/c/d"s, "c/d"s},
    {"."s, "a/b"s, "a/b"s},
    {"."s, ".."s, ".."s},
    {""s, "../../."s, "../.."s},

    // can't do purely lexically
    {".."s, "."s, "err"s},
    {".."s, "a"s, "err"s},
    {"../.."s, ".."s, "err"s},
    {"a"s, "/a"s, "err"s},
    {"/a"s, "a"s, "err"s},
};

const std::vector<RelTests> winreltests = {
    {R"(C:a\b\c)"s, R"(C:a/b/d)"s, R"(..\d)"s},
    {R"(C:\)"s, R"(D:\)"s, R"(err)"s},
    {R"(C:)"s, R"(D:)"s, R"(err)"s},
    {R"(C:\Projects)"s, R"(c:\projects\src)"s, R"(src)"s},
    {R"(C:\Projects)"s, R"(c:\projects)"s, R"(.)"s},
    {R"(C:\Projects\a\..)"s, R"(c:\projects)"s, R"(.)"s},
    {R"(\\host\share)"s, R"(\\host\share\file.txt)"s, R"(file.txt)"s},
};

const std::vector<VolumeNameTest> volumenametests = {
    {R"(c:/foo/bar)"s, R"(c:)"s},
    {R"(c:)"s, R"(c:)"s},
    {R"(c:\)"s, R"(c:)"s},
    {R"(2:)"s, R"(2:)"s},
    {R"()"s, R"()"s},
    {R"(\\\host)"s, R"(\\\host)"s},
    {R"(\\\host\)"s, R"(\\\host)"s},
    {R"(\\\host\share)"s, R"(\\\host)"s},
    {R"(\\\host\\share)"s, R"(\\\host)"s},
    {R"(\\host)"s, R"(\\host)"s},
    {R"(//host)"s, R"(\\host)"s},
    {R"(\\host\)"s, R"(\\host\)"s},
    {R"(//host/)"s, R"(\\host\)"s},
    {R"(\\host\share)"s, R"(\\host\share)"s},
    {R"(//host/share)"s, R"(\\host\share)"s},
    {R"(\\host\share\)"s, R"(\\host\share)"s},
    {R"(//host/share/)"s, R"(\\host\share)"s},
    {R"(\\host\share\foo)"s, R"(\\host\share)"s},
    {R"(//host/share/foo)"s, R"(\\host\share)"s},
    {R"(\\host\share\\foo\\\bar\\\\baz)"s, R"(\\host\share)"s},
    {R"(//host/share//foo///bar////baz)"s, R"(\\host\share)"s},
    {R"(\\host\share\foo\..\bar)"s, R"(\\host\share)"s},
    {R"(//host/share/foo/../bar)"s, R"(\\host\share)"s},
    {R"(\\..\..\a)"s, R"()"s},
    {R"(//../../a)"s, R"()"s},
    {R"(\\i\..\c$)"s, R"()"s},
    {R"(//./UNC/../share)"s, R"()"s},
    {R"(//?/../x)"s, R"()"s},
    {R"(//./../x)"s, R"()"s},
    {R"(//.../share)"s, R"(\\...\share)"s},
    {R"(//host/...)"s, R"(\\host\...)"s},
    {R"(//?/..x)"s, R"(\\?\..x)"s},
    {R"(//.)"s, R"(\\.)"s},
    {R"(//./)"s, R"(\\.\)"s},
    {R"(//./NUL)"s, R"(\\.\NUL)"s},
    {R"(//?)"s, R"(\\?)"s},
    {R"(//?/)"s, R"(\\?\)"s},
    {R"(//?/NUL)"s, R"(\\?\NUL)"s},
    {R"(/??)"s, R"(\??)"s},
    {R"(/??/)"s, R"(\??\)"s},
    {R"(/??/NUL)"s, R"(\??\NUL)"s},
    {R"(//./a/b)"s, R"(\\.\a)"s},
    {R"(//./C:)"s, R"(\\.\C:)"s},
    {R"(//./C:/)"s, R"(\\.\C:)"s},
    {R"(//./C:/a/b/c)"s, R"(\\.\C:)"s},
    {R"(//./UNC/host/share/a/b/c)"s, R"(\\.\UNC\host\share)"s},
    {R"(//?/UNC/host/share/a/b/c)"s, R"(\\?\UNC\host\share)"s},
    {R"(/??/UNC/host/share/a/b/c)"s, R"(\??\UNC\host\share)"s},
    {R"(//./UNC/host)"s, R"(\\.\UNC\host)"s},
    {R"(//./UNC/host\)"s, R"(\\.\UNC\host\)"s},
    {R"(//./UNC)"s, R"(\\.\UNC)"s},
    {R"(//./UNC/)"s, R"(\\.\UNC\)"s},
    {R"(\\?\x)"s, R"(\\?\x)"s},
    {R"(\??\x)"s, R"(\??\x)"s},
};

std::string str(const string& s) { return std::string(s.view()); }

std::string fromSlash(const std::string& s) { return str(filepath::FromSlash(s)); }

TEST(GoFilepathWindows, Clean) {
    std::vector<PathTest> tests = cleantests;
    for (auto& t : tests) t.result = fromSlash(t.result);
    tests.insert(tests.end(), wincleantests.begin(), wincleantests.end());
    for (const auto& t : tests) {
        EXPECT_EQ(str(filepath::Clean(t.path)), t.result) << "Clean(" << t.path << ")";
        EXPECT_EQ(str(filepath::Clean(t.result)), t.result) << "Clean(" << t.result << ")";
    }
}

TEST(GoFilepathWindows, IsLocal) {
    std::vector<IsLocalTest> tests = islocaltests;
    tests.insert(tests.end(), winislocaltests.begin(), winislocaltests.end());
    for (const auto& t : tests) EXPECT_EQ(filepath::IsLocal(t.path), t.isLocal) << "IsLocal(" << t.path << ")";
}

TEST(GoFilepathWindows, Localize) {
    std::vector<LocalizeTest> tests = localizetests;
    tests.insert(tests.end(), winlocalizetests.begin(), winlocalizetests.end());
    for (auto& t : tests) t.want = fromSlash(t.want);
    for (const auto& t : tests) {
        auto [got, err] = filepath::Localize(t.path);
        EXPECT_EQ(str(got), t.want) << "Localize(" << t.path << ")";
        EXPECT_EQ(!err, !t.want.empty()) << "Localize(" << t.path << "): " << err;
    }
}

TEST(GoFilepathWindows, FromAndToSlash) {
    const std::vector<PathTest> slashtests = {
        {"", ""}, {"/", "\\"}, {"/a/b", "\\a\\b"}, {"a//b", "a\\\\b"},
    };
    for (const auto& t : slashtests) {
        EXPECT_EQ(str(filepath::FromSlash(t.path)), t.result) << t.path;
        EXPECT_EQ(str(filepath::ToSlash(t.result)), t.path) << t.result;
    }
}

TEST(GoFilepathWindows, SplitList) {
    std::vector<SplitListTest> tests = splitlisttests;
    tests.insert(tests.end(), winsplitlisttests.begin(), winsplitlisttests.end());
    for (const auto& t : tests) {
        auto l = filepath::SplitList(t.list);
        std::vector<std::string> got;
        for (const auto& s : l) got.push_back(str(s));
        EXPECT_EQ(got, t.result) << "SplitList(" << t.list << ")";
    }
}

TEST(GoFilepathWindows, Split) {
    std::vector<SplitTest> tests = unixsplittests;
    tests.insert(tests.end(), winsplittests.begin(), winsplittests.end());
    for (const auto& t : tests) {
        auto [d, f] = filepath::Split(t.path);
        EXPECT_EQ(str(d), t.dir) << "Split(" << t.path << ")";
        EXPECT_EQ(str(f), t.file) << "Split(" << t.path << ")";
    }
}

TEST(GoFilepathWindows, Join) {
    std::vector<JoinTest> tests = jointests;
    tests.insert(tests.end(), winjointests.begin(), winjointests.end());
    for (const auto& t : tests) {
        std::vector<std::string_view> elem(t.elem.begin(), t.elem.end());
        EXPECT_EQ(str(filepath::Join(std::span<const std::string_view>(elem))), fromSlash(t.path))
            << "Join(" << (t.elem.empty() ? "" : t.elem[0]) << ", ...)";
    }
}

TEST(GoFilepathWindows, Ext) {
    for (const auto& t : exttests) EXPECT_EQ(str(filepath::Ext(t.path)), t.ext) << "Ext(" << t.path << ")";
}

TEST(GoFilepathWindows, Base) {
    std::vector<PathTest> tests = basetests;
    // Make the Unix tests work on Windows.
    for (auto& t : tests) t.result = str(filepath::Clean(t.result));
    tests.insert(tests.end(), winbasetests.begin(), winbasetests.end());
    for (const auto& t : tests) EXPECT_EQ(str(filepath::Base(t.path)), t.result) << "Base(" << t.path << ")";
}

TEST(GoFilepathWindows, Dir) {
    std::vector<PathTest> tests = dirtests;
    for (auto& t : tests) t.result = str(filepath::Clean(t.result));
    tests.insert(tests.end(), windirtests.begin(), windirtests.end());
    for (const auto& t : tests) EXPECT_EQ(str(filepath::Dir(t.path)), t.result) << "Dir(" << t.path << ")";
}

TEST(GoFilepathWindows, IsAbs) {
    std::vector<IsAbsTest> tests = winisabstests;
    // All non-windows tests should fail, because they have no volume
    // letter.
    for (const auto& t : isabstests) tests.push_back({t.path, false});
    // All non-windows tests should work as intended if prefixed with a
    // volume letter.
    for (const auto& t : isabstests) tests.push_back({"c:" + t.path, t.isAbs});
    for (const auto& t : tests) EXPECT_EQ(filepath::IsAbs(t.path), t.isAbs) << "IsAbs(" << t.path << ")";
}

TEST(GoFilepathWindows, Rel) {
    std::vector<RelTests> tests = reltests;
    for (auto& t : tests) t.want = fromSlash(t.want);
    tests.insert(tests.end(), winreltests.begin(), winreltests.end());
    for (const auto& t : tests) {
        auto [got, err] = filepath::Rel(t.root, t.path);
        if (t.want == "err") {
            EXPECT_TRUE(err) << "Rel(" << t.root << ", " << t.path << ") = " << got << ", want error";
            continue;
        }
        EXPECT_FALSE(err) << "Rel(" << t.root << ", " << t.path << "): " << err;
        EXPECT_EQ(str(got), t.want) << "Rel(" << t.root << ", " << t.path << ")";
    }
}

TEST(GoFilepathWindows, VolumeName) {
    for (const auto& v : volumenametests) {
        EXPECT_EQ(str(filepath::VolumeName(v.path)), v.vol) << "VolumeName(" << v.path << ")";
    }
}

TEST(GoFilepathWindows, Issue52476) {
    const std::vector<RelTests> tests = {
        {R"(..\.)", R"(C:)", R"(..\C:)"},
        {R"(..)", R"(C:)", R"(..\C:)"},
        {R"(.)", R"(:)", R"(.\:)"},
        {R"(.)", R"(C:)", R"(.\C:)"},
        {R"(.)", R"(C:/a/b/../c)", R"(.\C:\a\c)"},
        {R"(.)", R"(\C:)", R"(.\C:)"},
        {R"(C:\)", R"(.)", R"(C:\)"},
        {R"(C:\)", R"(C:\)", R"(C:\C:)"},
        {R"(C)", R"(:)", R"(C\:)"},
        {R"(\.)", R"(C:)", R"(\C:)"},
        {R"(\)", R"(C:)", R"(\C:)"},
    };
    for (const auto& t : tests) {
        EXPECT_EQ(str(filepath::Join(t.root, t.path)), t.want) << "Join(" << t.root << ", " << t.path << ")";
    }
}

TEST(GoFilepathWindows, AbsWindows) {
    const std::vector<PathTest> tests = {
        {R"(C:\foo)", R"(C:\foo)"},
        {R"(\\host\share\foo)", R"(\\host\share\foo)"},
        {R"(\\host)", R"(\\host)"},
        {R"(\\.\NUL)", R"(\\.\NUL)"},
        {R"(NUL)", R"(\\.\NUL)"},
        {R"(COM1)", R"(\\.\COM1)"},
        {R"(a/NUL)", R"(\\.\NUL)"},
    };
    for (const auto& t : tests) {
        auto [got, err] = filepath::Abs(t.path);
        EXPECT_FALSE(err) << "Abs(" << t.path << "): " << err;
        EXPECT_EQ(str(got), t.result) << "Abs(" << t.path << ")";
    }
}

// TestAbs, with Windows' absolute directories.
TEST(GoFilepathWindows, Abs) {
    TempDir root;
    Chdir cd(root.path());
    for (const char* dir : {"a", "a/b", "a/b/c"}) ASSERT_FALSE(os::Mkdir(dir, 0777)) << dir;
    auto [wd, err] = os::Getwd();
    ASSERT_FALSE(err) << err;
    const std::vector<std::string> absTests = {
        ".", "b", "b/", "../a", "../a/b", "../a/b/./c/../../.././a", "../a/b/./c/../../.././a/", "$", "$/.", "$/a/../a/b",
        "$/a/b/c/../../.././a", "$/a/b/c/../../.././a/",
    };
    ASSERT_FALSE(os::Chdir(str(wd) + "\\a"));
    for (std::string path : absTests) {
        if (auto i = path.find('$'); i != std::string::npos) path.replace(i, 1, str(wd));
        auto [info, serr] = os::Stat(path);
        ASSERT_FALSE(serr) << path << ": " << serr;
        auto [abspath, aerr] = filepath::Abs(path);
        ASSERT_FALSE(aerr) << "Abs(" << path << "): " << aerr;
        auto [absinfo, serr2] = os::Stat(str(abspath));
        ASSERT_FALSE(serr2) << abspath << ": " << serr2;
        EXPECT_TRUE(os::SameFile(absinfo, info)) << "Abs(" << path << ")=" << abspath << ", not the same file";
        EXPECT_TRUE(filepath::IsAbs(str(abspath))) << "Abs(" << path << ")=" << abspath << ", not an absolute path";
        EXPECT_EQ(str(abspath), str(filepath::Clean(str(abspath)))) << "Abs(" << path << ") isn't clean";
    }
}

TEST(GoFilepathWindows, Match) {
    struct MatchTest {
        std::string pattern, s;
        bool match;
        error err;
    };
    const std::vector<MatchTest> matchTests = {
        {"abc", "abc", true, nullptr},
        {"*", "abc", true, nullptr},
        {"*c", "abc", true, nullptr},
        {"a*", "a", true, nullptr},
        {"a*", "abc", true, nullptr},
        {"a*", "ab/c", false, nullptr},
        {"a*/b", "abc/b", true, nullptr},
        {"a*/b", "a/c/b", false, nullptr},
        {"a*b*c*d*e*/f", "axbxcxdxe/f", true, nullptr},
        {"a*b*c*d*e*/f", "axbxcxdxexxx/f", true, nullptr},
        {"a*b*c*d*e*/f", "axbxcxdxe/xxx/f", false, nullptr},
        {"a*b*c*d*e*/f", "axbxcxdxexxx/fff", false, nullptr},
        {"a*b?c*x", "abxbbxdbxebxczzx", true, nullptr},
        {"a*b?c*x", "abxbbxdbxebxczzy", false, nullptr},
        {"ab[c]", "abc", true, nullptr},
        {"ab[b-d]", "abc", true, nullptr},
        {"ab[e-g]", "abc", false, nullptr},
        {"ab[^c]", "abc", false, nullptr},
        {"ab[^b-d]", "abc", false, nullptr},
        {"ab[^e-g]", "abc", true, nullptr},
        {"a?b", "a☺b", true, nullptr},
        {"a[^a]b", "a☺b", true, nullptr},
        {"a???b", "a☺b", false, nullptr},
        {"a[^a][^a][^a]b", "a☺b", false, nullptr},
        {"[a-ζ]*", "α", true, nullptr},
        {"*[a-ζ]", "A", false, nullptr},
        {"a?b", "a/b", false, nullptr},
        {"a*b", "a/b", false, nullptr},
        {"[]a]", "]", false, filepath::ErrBadPattern},
        {"[-]", "-", false, filepath::ErrBadPattern},
        {"[x-]", "x", false, filepath::ErrBadPattern},
        {"[x-]", "-", false, filepath::ErrBadPattern},
        {"[x-]", "z", false, filepath::ErrBadPattern},
        {"[-x]", "x", false, filepath::ErrBadPattern},
        {"[-x]", "-", false, filepath::ErrBadPattern},
        {"[-x]", "a", false, filepath::ErrBadPattern},
        {"[a-b-c]", "a", false, filepath::ErrBadPattern},
        {"[", "a", false, filepath::ErrBadPattern},
        {"[^", "a", false, filepath::ErrBadPattern},
        {"[^bc", "a", false, filepath::ErrBadPattern},
        {"a[", "a", false, filepath::ErrBadPattern},
        {"a[", "ab", false, filepath::ErrBadPattern},
        {"a[", "x", false, filepath::ErrBadPattern},
        {"a/b[", "x", false, filepath::ErrBadPattern},
        {"*x", "xxx", true, nullptr},
    };
    // Go's table less the patterns with '\', which Windows' Match takes
    // as a separator, not an escape.
    for (const auto& tt : matchTests) {
        std::string pattern = str(filepath::Clean(tt.pattern));
        std::string s = str(filepath::Clean(tt.s));
        auto [ok, err] = filepath::Match(pattern, s);
        EXPECT_EQ(ok, tt.match) << "Match(" << pattern << ", " << s << ")";
        EXPECT_EQ(err, tt.err) << "Match(" << pattern << ", " << s << ")";
    }
}

// TestGlob and TestGlobError, in a directory of the test's own.
TEST(GoFilepathWindows, Glob) {
    TempDir root;
    ASSERT_FALSE(os::MkdirAll(str(filepath::Join(root.path(), "filepath")), 0777));
    ASSERT_FALSE(os::WriteFile(str(filepath::Join(root.path(), "filepath", "match.go")), "x"sv, 0666));
    Chdir cd(str(filepath::Join(root.path(), "filepath")));
    const std::vector<PathTest> globTests = {
        {"match.go", "match.go"},
        {"mat?h.go", "match.go"},
        {"*", "match.go"},
        {"../*/match.go", "../filepath/match.go"},
    };
    for (const auto& tt : globTests) {
        std::string pattern = str(filepath::Clean(tt.path));
        std::string result = str(filepath::Clean(tt.result));
        auto [matches, err] = filepath::Glob(pattern);
        ASSERT_FALSE(err) << "Glob error for " << pattern << ": " << err;
        EXPECT_TRUE(std::any_of(matches.begin(), matches.end(), [&](const string& m) { return m == result; }))
            << "Glob(" << pattern << ") doesn't have " << result;
    }
    for (const char* pattern : {"nonexist/*", "nonexist/*/*"}) {
        auto [matches, err] = filepath::Glob(pattern);
        EXPECT_FALSE(err) << pattern;
        EXPECT_TRUE(matches.empty()) << pattern;
    }
    // A volume name and a root directory: cleanGlobPathWindows.
    auto [wd, werr] = os::Getwd();
    ASSERT_FALSE(werr);
    std::string vol = str(filepath::VolumeName(str(wd)));
    auto [m, gerr] = filepath::Glob(vol + "\\*");
    EXPECT_FALSE(gerr) << gerr;
    EXPECT_FALSE(m.empty()) << vol << "\\*";
    for (const auto& e : m) EXPECT_TRUE(str(e).starts_with(vol + "\\")) << e;
}

TEST(GoFilepathWindows, GlobError) {
    for (const char* pattern : {"[]", "nonexist/[]"}) {
        auto [_, err] = filepath::Glob(pattern);
        EXPECT_EQ(err, filepath::ErrBadPattern) << "Glob(" << pattern << ")";
    }
}

// TestWalk's tree, on Windows' paths.
TEST(GoFilepathWindows, WalkDir) {
    TempDir root;
    Chdir cd(root.path());
    for (const char* d : {"a", "a/b", "a/c", "a/c/d"}) ASSERT_FALSE(os::Mkdir(d, 0777));
    for (const char* f : {"a/x", "a/b/y", "a/c/d/z"}) ASSERT_FALSE(os::WriteFile(f, ""sv, 0666));
    std::vector<std::string> seen;
    error err = filepath::WalkDir("a", [&](std::string_view path, const ptr<fs::DirEntry>& d, error err) -> error {
        if (err) return err;
        seen.push_back(std::string(path) + (d->IsDir() ? "/" : ""));
        return nullptr;
    });
    ASSERT_FALSE(err) << err;
    const std::vector<std::string> want = {"a/", R"(a\b/)", R"(a\b\y)", R"(a\c/)", R"(a\c\d/)", R"(a\c\d\z)", R"(a\x)"};
    EXPECT_EQ(seen, want);
    seen.clear();
    err = filepath::Walk("a", [&](std::string_view path, const ptr<fs::FileInfo>& info, error err) -> error {
        if (err) return err;
        if (info->IsDir() && info->Name() == "c") return filepath::SkipDir;
        seen.push_back(std::string(path));
        return nullptr;
    });
    ASSERT_FALSE(err) << err;
    const std::vector<std::string> want2 = {"a", R"(a\b)", R"(a\b\y)", R"(a\x)"};
    EXPECT_EQ(seen, want2);
}

TEST(GoFilepathWindows, DriveLetterInEvalSymlinks) {
    auto [wd, err] = os::Getwd();
    ASSERT_FALSE(err);
    ASSERT_GE(wd.size(), 3u) << "Current directory path " << wd << " is too short";
    std::string lp = str(strings::ToLower(wd)), up = str(strings::ToUpper(wd));
    auto [flp, err1] = filepath::EvalSymlinks(lp);
    ASSERT_FALSE(err1) << "EvalSymlinks(" << lp << "): " << err1;
    auto [fup, err2] = filepath::EvalSymlinks(up);
    ASSERT_FALSE(err2) << "EvalSymlinks(" << up << "): " << err2;
    EXPECT_EQ(str(flp), str(fup));
}

TEST(GoFilepathWindows, EvalSymlinksCanonicalNames) {
    // EvalSymlinks gives a path as the file system spells it.
    TempDir tmp;
    for (const char* d : {"test", "test.dir", "test.dir.sub"}) {
        std::string dir = str(filepath::Join(tmp.path(), d));
        ASSERT_FALSE(os::Mkdir(dir, 0777));
        std::string upper = str(filepath::Join(tmp.path(), str(strings::ToUpper(string(d)))));
        auto [got, err] = filepath::EvalSymlinks(upper);
        ASSERT_FALSE(err) << "EvalSymlinks(" << upper << "): " << err;
        auto [want, err2] = filepath::EvalSymlinks(dir);
        ASSERT_FALSE(err2) << err2;
        EXPECT_EQ(str(got), str(want)) << "EvalSymlinks(" << upper << ")";
        EXPECT_EQ(str(filepath::Base(str(got))), d);
    }
}

}  // namespace filepath_windows_test

#endif  // _WIN32
