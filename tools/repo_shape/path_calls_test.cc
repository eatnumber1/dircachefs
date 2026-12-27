// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/path_calls.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// In the shapes of bedrock/syscalls.h: a string that is no path, too.
constexpr std::string_view kSyscalls = R"(
// open(2), with a path.
absl::StatusOr<FileDescriptor> open(std::string_view path, int flags,
                                    mode_t mode = 0);
absl::StatusOr<FileDescriptor> mkstemp(std::string &pattern);
absl::StatusOr<struct stat> fstat(const FileDescriptor &fd);
absl::StatusOr<FileDescriptor> openat(DirFd dirfd, std::string_view pathname,
                                      int flags = 0, mode_t mode = 0);
absl::Status symlinkat(std::string_view target, DirFd newdirfd,
                       std::string_view linkpath);
void syslog(int priority, std::string_view message);
absl::Status mount(const char *source, std::string_view target,
                   const char *fstype, unsigned long flags, const void *data);
)";
constexpr std::string_view kBacking = R"(
absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dirfd,
                                             std::string_view pathname);
absl::Status BackingTruncate(std::string_view path, off_t length);
absl::StatusOr<int> BackingIoctl(const FileDescriptor &fd, auto &&...args) {
  return syscalls::ioctl(fd, args...);
}
)";

TEST(PathWrappersOf, ReadsTheParameters) {
  PathWrappers syscalls = PathWrappersOf(kSyscalls);
  EXPECT_THAT(syscalls.path_only, ElementsAre("mkstemp", "mount", "open"));
  EXPECT_THAT(syscalls.at, ElementsAre("openat", "symlinkat"));
  PathWrappers backing = PathWrappersOf(kBacking);
  EXPECT_THAT(backing.path_only, ElementsAre("BackingTruncate"));
  EXPECT_THAT(backing.at, ElementsAre("BackingOpenat"));
}

// The calls in `text`, each as "LINE FUNCTION CALL".
std::vector<std::string> CallsIn(std::string_view path, std::string_view text) {
  std::vector<std::string> calls;
  for (const PathCall &call :
       PathCallsOf({.path = std::string(path), .text = text},
                   PathWrappersOf(kSyscalls), PathWrappersOf(kBacking))) {
    calls.push_back(
        absl::StrCat(call.line, " ", call.function, " ", call.call));
  }
  return calls;
}

std::string InFunction(std::string_view statement) {
  return absl::StrCat("void F() {\n  ", statement, ";\n}\n");
}

TEST(PathCallsOf, FindsACallThatTakesOnlyAPath) {
  EXPECT_THAT(CallsIn("dcfs/a.cc",
                      "namespace dcfs {\nvoid Start() {\n"
                      "  syscalls::open(p, 0);\n"
                      "  auto f = [&]() {\n"
                      "    if (x) { ::bedrock::syscalls::mkstemp(p); }\n"
                      "  };\n}\n}\nauto kFd = dcfs::syscalls::open(p, 0);\n"),
              ElementsAre("3 Start syscalls::open", "5 Start syscalls::mkstemp",
                          "9 (file scope) syscalls::open"));
}

TEST(PathCallsOf, FindsAnAtCallFromTheCurrentDirectoryOrTheRoot) {
  for (std::string_view call :
       {"BackingOpenat(DirFd::Cwd(), name)", "BackingOpenat(DirFd::kCwd, name)",
        "dcfs::BackingOpenat(DirFd::Cwd(), name)",
        "::bedrock::BackingOpenat(DirFd::Cwd(), name)",
        R"(BackingOpenat(dir, "/etc/x"))",
        R"(BackingOpenat(dir, absl::StrCat("/proc/", pid, "/stat")))",
        "BackingOpenat(dir, ProcFdPath(fd))",
        "BackingOpenat(dir, ProcFdInfoPath(fd))"}) {
    EXPECT_THAT(CallsIn("dcfs/a.h", InFunction(call)),
                ElementsAre("2 F BackingOpenat"))
        << call;
  }
  EXPECT_THAT(CallsIn("dcfs/a.cc",
                      InFunction("syscalls::symlinkat(t, DirFd::Cwd(), name)")),
              ElementsAre("2 F syscalls::symlinkat"));
  // What follows a call is no argument of it.
  EXPECT_THAT(
      CallsIn("dcfs/a.h", InFunction(R"re(BackingOpenat(dir, n), "/x")re")),
      IsEmpty());
  EXPECT_THAT(CallsIn("dcfs/a.cc", R"(int x = syscalls::openat(d, "/x")"),
              ElementsAre("1 (file scope) syscalls::openat"));
}

TEST(PathCallsOf, PassesOverWhatResolvesNoPath) {
  for (std::string_view statement :
       {"BackingOpenat(dir, name, 0)", "syscalls::openat(\n parent, \"child\")",
        "BackingIoctl(fd, 0)", "syscalls::fstat(fd)",
        R"(syscalls::syslog(1, "/x"))", "// syscalls::open(p, 0)\n",
        "/* BackingTruncate(p, 0) */", "s = \"syscalls::open(p, 0)\"",
        "file.BackingTruncate(p)", "ptr->BackingTruncate(p)", "std::open(p)",
        "other::BackingTruncate(p)", "other::syscalls::open(p)", "open(p)"}) {
    EXPECT_THAT(CallsIn("dcfs/a.h", InFunction(statement)), IsEmpty())
        << statement;
  }
  EXPECT_THAT(CallsIn("dcfs/a.h",
                      "namespace dcfs {\nabsl::Status BackingTruncate(\n"
                      "    std::string_view path, off_t length);\n}\n"),
              IsEmpty());
}

TEST(PathCallsOf, ReadsPlainNamesWhereTheWrappersAreIncluded) {
  std::string cut = InFunction("BackingTruncate(p, 0)");
  EXPECT_THAT(CallsIn("dcfs/a.cc", cut), IsEmpty());
  EXPECT_THAT(CallsIn("dcfs/a.h", cut), ElementsAre("2 F BackingTruncate"));
  EXPECT_THAT(
      CallsIn("dcfs/a.cc",
              absl::StrCat(cut, "#include \"bedrock/backing_syscalls.h\"\n")),
      ElementsAre("2 F BackingTruncate"));
}

}  // namespace
}  // namespace dcfs
