// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/path_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr std::string_view kStart = "void Start() {\n  syscalls::open(p);\n}\n";
constexpr std::string_view kStartRow =
    "dcfs/a.cc | Start | startup: opens SOURCE\n";

std::vector<std::string> PathsWith(SourceTree::Files headers,
                                   const SourceTree::Files &shipped,
                                   std::string_view listed) {
  headers[std::string(kPathsList)] =
      absl::StrCat("# path | function | reason\n", listed);
  return TextsOfRealRules(
      FdsNeverPaths(SourceTree(headers), SourceTree(shipped)));
}

std::vector<std::string> Paths(const SourceTree::Files &shipped,
                               std::string_view listed = "") {
  return PathsWith(
      {{std::string(kSyscallsHeader), "int open(std::string_view path);\n"},
       {std::string(kBackingHeader), "int BackingStat(const char *path);\n"}},
      shipped, listed);
}

TEST(FdsNeverPaths, RefusesACallWithoutARow) {
  EXPECT_THAT(Paths({{"dcfs/a.cc", std::string(kStart)}}),
              ElementsAre(StartsWith(
                  "dcfs/a.cc:2: Start: calls syscalls::open, which resolves a "
                  "path from the current directory or from / ")));
  EXPECT_THAT(Paths({{"dcfs/a.h", "void F() { BackingStat(p); }\n"}}),
              ElementsAre(HasSubstr("F: calls BackingStat, ")));
  // The row is of a function in a file.
  EXPECT_THAT(Paths({{"dcfs/a.cc", std::string(kStart)},
                     {"dcfs/b.cc", std::string(kStart)}},
                    kStartRow),
              ElementsAre(StartsWith("dcfs/b.cc:2: ")));
}

// PrepareDaemon's row says nothing of its caller.
TEST(FdsNeverPaths, RefusesACallAfterTheMount) {
  EXPECT_THAT(Paths({{"dcfs/main.cc",
                      "void PrepareDaemon() { syscalls::open(p); }\n"
                      "void RunDaemon() {\n  PrepareDaemon();\n"
                      "  fuse_session_mount(session, mountpoint);\n"
                      "  syscalls::open(\"/run/x\");\n}\n"}},
                    "dcfs/main.cc | PrepareDaemon | startup: SOURCE\n"),
              ElementsAre(StartsWith("dcfs/main.cc:5: RunDaemon: calls ")));
}

TEST(FdsNeverPaths, TakesACallWithItsRow) {
  EXPECT_THAT(Paths({{"dcfs/a.cc", std::string(kStart)}}, kStartRow),
              IsEmpty());
  for (std::string_view owner : {"Product", "Mechanization"}) {
    EXPECT_THAT(Paths({{"dcfs/a.cc", std::string(kStart)}},
                      absl::StrCat("finding | dcfs/a.cc:Start | owner: ", owner,
                                   " | fds-only\n")),
                IsEmpty())
        << owner;
  }
}

TEST(FdsNeverPaths, ReadsOnlyTheProductsCallers) {
  for (std::string_view path :
       {"sqlite/a.cc", "tools/a.cc", "dcfs/a.c", "bedrock/syscalls.cc",
        "bedrock/syscalls_process.cc", "bedrock/backing_syscalls.cc",
        "dcfs/syscalls_flock.cc"}) {
    EXPECT_THAT(Paths({{std::string(path), std::string(kStart)}}), IsEmpty())
        << path;
  }
}

TEST(FdsNeverPaths, RefusesARowThatNoCallNeeds) {
  for (std::string_view row :
       {kStartRow, std::string_view(
                       "finding | dcfs/a.cc:Start | owner: Product | why\n")}) {
    EXPECT_THAT(Paths({{"dcfs/a.cc", "void Start() {}\n"}}, row),
                ElementsAre(StartsWith(
                    "tools/repo_shape_fds_never_paths.txt: lists dcfs/a.cc | "
                    "Start, which calls no wrapper that resolves a path")))
        << row;
  }
}

TEST(FdsNeverPaths, RefusesASecondRow) {
  EXPECT_THAT(Paths({{"dcfs/a.cc", std::string(kStart)}},
                    absl::StrCat(kStartRow, kStartRow)),
              ElementsAre(HasSubstr("lists dcfs/a.cc | Start 2 times")));
}

TEST(FdsNeverPaths, RefusesARowOfAnotherForm) {
  for (std::string_view row : {"dcfs/a.cc | Start\n", "dcfs/a.cc | Start | \n",
                               "dcfs/a.cc | | why\n", "| Start | why\n"}) {
    EXPECT_THAT(Paths({}, row),
                ElementsAre(HasSubstr("`path | function | reason`")))
        << row;
  }
  for (std::string_view row :
       {"finding | dcfs/a.cc:Start | owner: Someone | why\n",
        "finding | dcfs/a.cc:Start | Product | why\n",
        "finding | dcfs/a.cc:Start | owner: Product\n",
        "finding | dcfs/a.cc:Start | owner: Product | \n",
        "finding | dcfs/a.cc | owner: Product | why\n",
        "finding | :Start | owner: Product | why\n"}) {
    EXPECT_THAT(Paths({}, row),
                ElementsAre(HasSubstr("`finding | PATH:FUNCTION | owner: "
                                      "Product|Mechanization | ruling`")))
        << row;
  }
}

TEST(FdsNeverPaths, RefusesAHeaderWithoutAWrapper) {
  EXPECT_THAT(
      PathsWith({{std::string(kSyscallsHeader),
                  "int openat(DirFd dir, "
                  "std::string_view pathname);"},
                 {std::string(kBackingHeader), "int f(int fd);\n"}},
                {}, ""),
      ElementsAre(StartsWith("bedrock/backing_syscalls.h: declares no wrapper "
                             "that takes a path")));
}

}  // namespace
}  // namespace dcfs
