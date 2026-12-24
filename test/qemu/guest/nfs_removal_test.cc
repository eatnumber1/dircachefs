// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs believes after it removed or replaced a name on an NFS backing,
// beside the client's own mount: the link count of the file's other name, and
// the directory's times. The NFS client makes a removal of a name that
// something holds a rename to .nfsXXXX, and removes that later, with no request
// that dcfs sees (fs/nfs/dir.c:nfs_unlink, Linux v6.12 and v6.18), so dcfs
// holds nothing of its own over one. dcfs is served by a thread of the test, as
// the daemon refuses NFS as a source for now.
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// How often the client has called `op`.
absl::StatusOr<int64_t> Calls(std::string_view op) {
  ASSIGN_OR_RETURN(std::string stats,
                   ReadFileToString("/proc/self/mountstats"));
  std::string field = absl::StrCat(op, ":");
  int64_t calls = 0;
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    int64_t count = 0;
    if (words.size() > 1 && words[0] == field &&
        absl::SimpleAtoi(words[1], &count)) {
      calls += count;
    }
  }
  return calls;
}

// What a stat of `path` tells that a removal changes.
std::string Stat(const std::string &path) {
  absl::StatusOr<struct statx> stx =
      BackingStatx(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS);
  if (!stx.ok()) return stx.status().ToString();
  return absl::StrFormat("nlink=%d size=%d mtime=%d.%09d ctime=%d.%09d",
                         stx->stx_nlink, stx->stx_size, stx->stx_mtime.tv_sec,
                         stx->stx_mtime.tv_nsec, stx->stx_ctime.tv_sec,
                         stx->stx_ctime.tv_nsec);
}

class NfsRemovalTest : public Cthon04Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(EnterDebian(), IsOk());
    ASSERT_THAT(StartServer(NfsVersion::kV4), IsOk());
    ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                          "rw,fsid=0,no_subtree_check,no_root_squash",
                          absl::StrCat("127.0.0.1:", kSrc)}),
                IsOk());
    ASSERT_THAT(
        InDebian(Command("/bin/mount", NfsMountArgs(NfsClientVersion::kV42,
                                                    "127.0.0.1:/", kNfs))),
        IsOk());
    ASSERT_OK_AND_ASSIGN(
        mount_,
        InProcessMount::Start(Outside(kNfs), Outside(kMnt), "/cache/dcfs.db"));
    ASSERT_THAT(Mkdir(Through("")), IsOk());
  }
  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Stop(), IsOk());
    Cthon04Test::TearDown();
  }
  static std::string Through(std::string_view name) {
    return absl::StrCat(Outside(kMnt), "/d/", name);
  }
  static std::string OnServer(std::string_view name) {
    return absl::StrCat(Outside(kSrc), "/d/", name);
  }

  // `name` is through dcfs what it is on the server.
  static void ExpectTheServers(std::string_view name, std::string_view when) {
    EXPECT_EQ(Stat(Through(name)), Stat(OnServer(name)))
        << "'" << name << "' " << when;
  }

  static void ExpectUnlinksAsTheServer();
  static void ExpectRenamesAsTheServer();
  static void ExpectNoXattrAsTheClient();

  // The directory's names on the server.
  static std::vector<std::string> Names() {
    return ListDirectory(OnServer("")).value_or(std::vector<std::string>{});
  }

  absl_nullable std::unique_ptr<InProcessMount> mount_;
};

// Each of a file's names in turn: the oldest is one that dcfs does not reach
// the file by, the newest one that it does.
void NfsRemovalTest::ExpectUnlinksAsTheServer() {
  for (mode_t type : {mode_t{S_IFREG}, mode_t{S_IFIFO}}) {
    SCOPED_TRACE(type == S_IFREG ? "a file" : "a FIFO");
    ASSERT_THAT(BackingMknodat(DirFd::Cwd(), Through("a"), type | 0644, 0),
                IsOk());
    for (std::string_view name : {"b", "c", "e"}) {
      ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Through("a"), DirFd::Cwd(),
                                Through(name), 0),
                  IsOk());
      ExpectTheServers("a", "after a link");
    }
    ASSERT_OK_AND_ASSIGN(int64_t renames, Calls("RENAME"));
    ASSERT_OK_AND_ASSIGN(int64_t removes, Calls("REMOVE"));
    for (std::string_view name : {"a", "e", "c"}) {
      ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through(name), 0), IsOk());
      std::string when = absl::StrCat("after the removal of ", name);
      ExpectTheServers("b", when);
      ExpectTheServers("", when);
    }
    EXPECT_THAT(Names(), testing::ElementsAre("b"));
    // The last name, and nothing of the file after it.
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("b"), 0), IsOk());
    ExpectTheServers("", "after the last removal");
    EXPECT_THAT(Names(), testing::IsEmpty());
    // One request for each, no rename.
    EXPECT_THAT(Calls("REMOVE"), IsOkAndHolds(removes + 4));
    EXPECT_THAT(Calls("RENAME"), IsOkAndHolds(renames));
  }
}

void NfsRemovalTest::ExpectRenamesAsTheServer() {
  for (std::string_view name : {"old", "new", "over"}) {
    // Not by an open for writing, after which dcfs holds the file.
    ASSERT_THAT(BackingMknodat(DirFd::Cwd(), Through(name), S_IFREG | 0644, 0),
                IsOk());
  }
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Through("old"), DirFd::Cwd(),
                            Through("old2"), 0),
              IsOk());
  ExpectTheServers("new", "before");
  ExpectTheServers("over", "before");
  ASSERT_OK_AND_ASSIGN(int64_t renames, Calls("RENAME"));
  // Over one of two names, and over an only one.
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Through("new"), DirFd::Cwd(),
                               Through("old2"), 0),
              IsOk());
  ExpectTheServers("old", "after a rename over its other name");
  ExpectTheServers("", "after a rename over one of two names");
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Through("old2"), DirFd::Cwd(),
                               Through("over"), 0),
              IsOk());
  ExpectTheServers("over", "after a rename over it");
  ExpectTheServers("", "after a rename over an only name");
  EXPECT_THAT(Calls("RENAME"), IsOkAndHolds(renames + 2));
  EXPECT_THAT(Names(), testing::ElementsAre("old", "over"));
}

// An xattr that is not there, of a file whose xattrs dcfs knows, is what the
// client says of it.
void NfsRemovalTest::ExpectNoXattrAsTheClient() {
  ASSERT_THAT(BackingMknodat(DirFd::Cwd(), Through("f"), S_IFREG | 0644, 0),
              IsOk());
  for (std::string_view name :
       {"user.none", "trusted.none", "security.capability"}) {
    auto ask = [name](const std::string &path) {
      return StatusToErrno(BackingGetxattr(path, name, nullptr, 0).status());
    };
    EXPECT_EQ(ask(Through("f")), ask(absl::StrCat(Outside(kNfs), "/d/f")))
        << name;
  }
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("f"), 0), IsOk());
}

TEST_F(NfsRemovalTest, WhatIsLeftIsTheServers) {
  ExpectUnlinksAsTheServer();
  ExpectNoXattrAsTheClient();
  ExpectRenamesAsTheServer();
}

}  // namespace
}  // namespace dcfs
