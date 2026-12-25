// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs believes after it removed or replaced a name on an NFS backing,
// beside the client's own mount: the link count of the file's other name, and
// the directory's times. The NFS client makes a removal of a name that
// something holds a rename to .nfsXXXX, and removes that later, with no request
// that dcfs sees (fs/nfs/dir.c:nfs_unlink, Linux v6.12 and v6.18), so dcfs
// holds nothing of its own over one. dcfs is served by a thread of the test, as
// the daemon refuses NFS as a source for now.
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/timestamps.h"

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
  // Of a file that was written through dcfs: the client may keep the time of
  // the write itself, by a delegation, and the server another
  // (fs/nfs/inode.c:nfs_update_delegated_mtime, seen on 7.3), so what the
  // client says on its own mount is compared, and the server's count.
  static void ExpectTheClients(std::string_view name, std::string_view when) {
    std::string native = Stat(absl::StrCat(Outside(kNfs), "/d/", name));
    EXPECT_EQ(Stat(Through(name)), native) << "'" << name << "' " << when;
    EXPECT_EQ(native.substr(0, native.find(' ')),
              Stat(OnServer(name)).substr(0, native.find(' ')));
  }

  static void ExpectUnlinksAsTheServer();
  static void ExpectRenamesAsTheServer();
  static void ExpectNoXattrAsTheClient();
  static void ExpectWrittenFilesAsTheServer();
  static void ExpectNothingLeftOfFilesRemovedWhileOpen();
  static void ExpectNothingLeftOfAFileRemovedWhileMapped();
  static void ExpectAFileThatCannotBeRemovedToStay();
  static void ExpectAnEarlyTimeAfterAnOpenFile();
  static void ExpectForgottenFilesToBeKnown();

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

// Files that were open for writing, and are closed, go as any other: one
// request each and no .nfs name, so their directory goes too.
void NfsRemovalTest::ExpectWrittenFilesAsTheServer() {
  auto write = [](std::string_view name, std::string_view text) {
    return WriteFile(Through(name), text);
  };
  ASSERT_OK_AND_ASSIGN(int64_t renames, Calls("RENAME"));
  ASSERT_THAT(Mkdir(Through("sub")), IsOk());
  for (std::string_view text : {"", "text"}) {  // `touch`, and a write
    ASSERT_THAT(write("sub/x", text), IsOk());
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("sub/x"), 0), IsOk());
    ExpectTheServers("sub", absl::StrCat("after '", text, "' went"));
  }
  EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("sub"), AT_REMOVEDIR),
              IsOk());
  ExpectTheServers("", "after the directory went");

  // One of two names, and a rename over a written file.
  ASSERT_THAT(write("one", "one"), IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Through("one"), DirFd::Cwd(),
                            Through("two"), 0),
              IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("two"), 0), IsOk());
  ExpectTheClients("one", "after its other name went");
  EXPECT_THAT(Calls("RENAME"), IsOkAndHolds(renames));
  ASSERT_THAT(write("over", "over"), IsOk());
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Through("one"), DirFd::Cwd(),
                               Through("over"), 0),
              IsOk());
  EXPECT_THAT(Calls("RENAME"), IsOkAndHolds(renames + 1));
  ExpectTheClients("over", "after a rename over it");
  ExpectTheServers("", "after a rename over a written file");
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("over"), 0), IsOk());
}

// A file that a program writes to as its name goes, its only one or not: the
// .nfs name goes with the program's close, so the directory can go.
void NfsRemovalTest::ExpectNothingLeftOfFilesRemovedWhileOpen() {
  for (bool other_name : {false, true}) {
    ASSERT_THAT(Mkdir(Through("sub")), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), Through("sub/x"),
                                       O_WRONLY | O_CREAT | O_CLOEXEC, 0644));
    if (other_name) {
      ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Through("sub/x"), DirFd::Cwd(),
                                Through("other"), 0),
                  IsOk());
    }
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("sub/x"), 0), IsOk());
    EXPECT_THAT(BackingPwrite(fd, "text", 4, 0), IsOkAndHolds(4));
    ASSERT_THAT(fd.Close(), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("sub"), AT_REMOVEDIR),
                IsOk())
        << (other_name ? "one of two names" : "the only name");
  }
  EXPECT_THAT(Stat(Through("other")), testing::HasSubstr("size=4"));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("other"), 0), IsOk());
}

// The same of a file that a program has mapped, and closed: the mapping keeps a
// .nfs name, and dcfs hears neither of it nor of its end. An open by the other
// name meanwhile gets the client's newest dentry of the file
// (fs/dcache.c:d_obtain_alias), that of the .nfs name, as "sub/x" was made
// last. Read, not pinned: else this passes though dcfs holds the file after it.
void NfsRemovalTest::ExpectNothingLeftOfAFileRemovedWhileMapped() {
  constexpr size_t kLength = 4;
  ASSERT_THAT(Mkdir(Through("sub")), IsOk());
  ASSERT_THAT(WriteFile(Through("other"), "text"), IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Through("other"), DirFd::Cwd(),
                            Through("sub/x"), 0),
              IsOk());
  void *address = nullptr;
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::Cwd(), Through("sub/x"), O_RDWR | O_CLOEXEC));
    ASSERT_OK_AND_ASSIGN(address, syscalls::mmap(nullptr, kLength, PROT_READ,
                                                 MAP_SHARED, fd, 0));
  }
  absl::Cleanup unmap = [&] {
    EXPECT_THAT(syscalls::munmap(address, kLength), IsOk());
  };
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("sub/x"), 0), IsOk());
  EXPECT_THAT(ListDirectory(OnServer("sub")),
              IsOkAndHolds(testing::ElementsAre(testing::StartsWith(".nfs"))));
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor again,
        BackingOpenat(DirFd::Cwd(), Through("other"), O_WRONLY | O_CLOEXEC));
  }
  std::move(unmap).Invoke();
  EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("sub"), AT_REMOVEDIR),
              IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("other"), 0), IsOk());
}

// chattr +i (`on`) or -i of `path`.
absl::Status SetImmutable(const std::string &path, bool on) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_CLOEXEC));
  int flags = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags).status());
  flags = on ? (flags | FS_IMMUTABLE_FL) : (flags & ~FS_IMMUTABLE_FL);
  return BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status();
}

// dcfs has let go of a written file when the server refuses its removal: the
// file reads right without a descriptor, before the kernel forgets it and
// after, and goes when it may.
void NfsRemovalTest::ExpectAFileThatCannotBeRemovedToStay() {
  ASSERT_THAT(Mkdir(Through("sub")), IsOk());
  ASSERT_THAT(WriteFile(Through("sub/x"), "text"), IsOk());
  ASSERT_THAT(SetImmutable(OnServer("sub"), true), IsOk());
  absl::Status removed = BackingUnlinkat(DirFd::Cwd(), Through("sub/x"), 0);
  ASSERT_THAT(SetImmutable(OnServer("sub"), false), IsOk());
  EXPECT_EQ(StatusToErrno(removed), EPERM) << removed;
  ExpectTheClients("sub/x", "after a removal that the server refused");
  ASSERT_THAT(WriteFile(Through("sub/x"), "longer text"), IsOk());
  ExpectTheClients("sub/x", "after another write");
  ASSERT_THAT(DropCaches(Outside(kSrc)), IsOk());
  ExpectTheClients("sub/x", "after the kernel forgot it");
  EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("sub/x"), 0), IsOk());
  EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("sub"), AT_REMOVEDIR),
              IsOk());
}

// The requests by which the client asks for attributes.
int64_t Questions() {
  int64_t questions = 0;
  for (std::string_view op : {"GETATTR", "LOOKUP", "ACCESS", "OPEN"}) {
    absl::StatusOr<int64_t> calls = Calls(op);
    EXPECT_THAT(calls, IsOk());
    if (calls.ok()) questions += *calls;
  }
  return questions;
}

// The kernel forgets many written files at once: each is asked for once, as
// when each is looked up natively, and dcfs's cache has it from then on.
void NfsRemovalTest::ExpectForgottenFilesToBeKnown() {
  constexpr int kFiles = 100;
  auto name = [](int i) { return absl::StrCat("forgotten", i); };
  auto native = [&](int i) {
    return absl::StrCat(Outside(kNfs), "/d/native", i);
  };
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_THAT(WriteFile(Through(name(i)), "text"), IsOk());
    ASSERT_THAT(WriteFile(native(i), "text"), IsOk());
  }
  int64_t before = Questions();
  ASSERT_OK_AND_ASSIGN(int64_t opens, Calls("OPEN"));
  ASSERT_THAT(DropCaches(Outside(kSrc)), IsOk());
  // The kernel hands the daemon at least two FORGETs for each other request
  // (fs/fuse/dev.c:fuse_dev_do_read), so this many see all of them served.
  ASSERT_OK_AND_ASSIGN(FileDescriptor mount,
                       BackingOpenat(DirFd::Cwd(), Outside(kMnt),
                                     O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_THAT(BackingFstatfs(mount), IsOk());
  }
  int64_t forgotten = Questions();
  for (int i = 0; i < kFiles; ++i) {
    EXPECT_THAT(Stat(Through(name(i))), testing::HasSubstr("size=4"));
  }
  int64_t asked = Questions();
  for (int i = 0; i < kFiles; ++i) {
    EXPECT_THAT(Stat(native(i)), testing::HasSubstr("size=4"));
  }
  int64_t natively = Questions() - asked;
  // chosen: a tenth, for the directories on the way.
  EXPECT_LE(forgotten - before, natively + (kFiles / 10));
  EXPECT_LE(asked - forgotten, kFiles / 10);
  EXPECT_THAT(Calls("OPEN"), IsOkAndHolds(opens));
}

// Not right yet (docs/design.md, "A removal"; row F1628): the removal of a file
// that a program has open renames it, and the server moves the directory's
// times once more when the .nfs name goes, after the program's close. Of that
// dcfs hears nothing. Once it does, this has to say so.
void NfsRemovalTest::ExpectAnEarlyTimeAfterAnOpenFile() {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), Through("open"),
                                     O_WRONLY | O_CREAT | O_CLOEXEC, 0644));
  std::vector<std::string> names = Names();
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Through("open"), 0), IsOk());
  EXPECT_THAT(Names(), testing::Contains(testing::StartsWith(".nfs")));
  ASSERT_OK_AND_ASSIGN(struct stat renamed,
                       BackingFstatat(DirFd::Cwd(), OnServer("")));
  ExpectTheServers("", "after an open file was renamed");
  ASSERT_THAT(WaitForTheClockPast(Outside(kSrc), renamed.st_mtim), IsOk());
  ASSERT_THAT(fd.Close(), IsOk());
  // The client sends the REMOVE by itself.
  while (Names().size() >= names.size()) {
  }
  EXPECT_NE(Stat(Through("")), Stat(OnServer("")));
}

TEST_F(NfsRemovalTest, WhatIsLeftIsTheServers) {
  ExpectUnlinksAsTheServer();
  ExpectNoXattrAsTheClient();
  ExpectWrittenFilesAsTheServer();
  ExpectNothingLeftOfFilesRemovedWhileOpen();
  ExpectNothingLeftOfAFileRemovedWhileMapped();
  ExpectAFileThatCannotBeRemovedToStay();
  ExpectRenamesAsTheServer();
  ExpectAnEarlyTimeAfterAnOpenFile();
  ExpectForgottenFilesToBeKnown();
}

}  // namespace
}  // namespace dcfs
