// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs believes after it removed or replaced a name on an NFS backing,
// beside the client's own mount: the link count of the file's other name, and
// the directory's times. The NFS client makes a removal of a name that
// something holds a rename to .nfsXXXX, and removes that later, with no request
// that dcfs sees (fs/nfs/dir.c:nfs_unlink, Linux v6.12 and v6.18), so dcfs
// holds nothing of its own over one, and renames a file that loses its last
// name, or that a program has by the name, to a hidden name itself. dcfs is
// served by a thread of the test, as the daemon refuses NFS as a source for
// now.
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_* macros)
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/file_handle.h"
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_cthon04.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/nfsd_delegations.h"
#include "test/qemu/guest/projects.h"
#include "test/qemu/guest/timestamps.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// What a stat of `path` tells that a removal changes.
std::string Stat(const std::string &path) {
  absl::StatusOr<struct statx> stx =
      BackingStatx(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS);
  if (!stx.ok()) return stx.status().ToString();
  return absl::StrFormat("nlink=%d size=%d mtime=%d.%09d ctime=%d.%09d",
                         stx->stx_nlink, stx->stx_size, stx->stx_mtime.tv_sec,
                         stx->stx_mtime.tv_nsec, stx->stx_ctime.tv_sec,
                         stx->stx_ctime.tv_nsec);
}

// On the server, for WaitForTheClockPast: no client looks into it, so that no
// delegation is recalled for the name made there.
constexpr std::string_view kClock = "/src/clock";

// The cache of the mount that most checks share.
constexpr char kDatabase[] = "/cache/dcfs.db";

// Another mount, for ExpectAnOpenToAskLittle.
constexpr std::string_view kKept = "/kept";

// In each of the directories that ExpectAnOpenToAskLittle lists.
constexpr int kListedFiles = 4;

// How a hidden name of dcfs's begins (dcfs/hidden_names.h).
constexpr char kHiddenPrefix[] = ".dcfs-removed-";

class NfsRemovalTest : public DcfsCthon04Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(EnterDebian(), IsOk());
    ASSERT_THAT(StartServer(NfsVersion::kV4), IsOk());
    ASSERT_THAT(NoteRecalls(), IsOk());
    ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                          "rw,fsid=0,no_subtree_check,no_root_squash",
                          absl::StrCat("127.0.0.1:", kSrc)}),
                IsOk());
    // Now, as Linux 7.3's client has a delegation of the root once it has
    // mounted, which the server would recall for a new name in it.
    ASSERT_THAT(Mkdir(Outside(kClock)), IsOk());
    for (std::string_view name : {"by_client", "by_dcfs"}) {
      std::string dir = absl::StrCat(Outside(kSrc), "/", name);
      ASSERT_THAT(Mkdir(dir), IsOk());
      for (int i = 0; i < kListedFiles; ++i) {
        ASSERT_THAT(WriteFile(absl::StrCat(dir, "/", i), "text"), IsOk());
      }
    }
    ASSERT_THAT(
        InDebian(Command("/bin/mount", NfsMountArgs(NfsClientVersion::kV42,
                                                    "127.0.0.1:/", kNfs))),
        IsOk());
    ASSERT_OK_AND_ASSIGN(
        mount_, InProcessMount::Start(Outside(kNfs), Outside(kMnt), kDatabase));
    ASSERT_THAT(Mkdir(Through("")), IsOk());
  }
  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Stop(), IsOk());
    DcfsCthon04Test::TearDown();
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

  // The same of a file whose other name is a hidden one, which the client and
  // the server count and dcfs does not.
  static void ExpectTheClientsWithOneName(std::string_view name,
                                          std::string_view when) {
    std::string native = Stat(absl::StrCat(Outside(kNfs), "/d/", name));
    EXPECT_THAT(native, testing::StartsWith("nlink=2 "));
    EXPECT_EQ(Stat(Through(name)),
              absl::StrReplaceAll(native, {{"nlink=2 ", "nlink=1 "}}))
        << "'" << name << "' " << when;
  }

  static void ExpectUnlinksAsTheServer();
  static void ExpectRenamesAsTheServer();
  static void ExpectNoXattrAsTheClient();
  static void ExpectWrittenFilesAsTheServer();
  static void ExpectNothingLeftOfFilesRemovedWhileOpen();
  static void ExpectNothingLeftOfAFileRemovedWhileMapped();
  static void ExpectAFileThatCannotBeRemovedToStay();
  static void ExpectTheTimeAfterAnOpenFile();
  static void ExpectForgottenFilesToBeKnown();
  static void ExpectOpenFilesToStay();
  static void ExpectAFileHeldByItsPathToStay();
  static void ExpectAnotherNamesDirectoryToGo();
  static void ExpectAFileOfAnotherProjectToGo();
  void ExpectAStartAfterACrashToFindWhatIsLeft();
  void ExpectAnOpenToAskLittle();
  void MountKept();
  void UnmountKept();

  // The directory's names on the server.
  static absl::StatusOr<std::vector<std::string>> Names() {
    return ListDirectory(OnServer(""));
  }

  absl_nullable std::unique_ptr<InProcessMount> mount_;
};

// Each of a file's names in turn: the oldest is one that dcfs does not reach
// the file by, the newest one that it does.
void NfsRemovalTest::ExpectUnlinksAsTheServer() {
  for (mode_t type : {mode_t{S_IFREG}, mode_t{S_IFIFO}}) {
    SCOPED_TRACE(type == S_IFREG ? "a file" : "a FIFO");
    ASSERT_THAT(BackingMknodat(DirFd::kCwd, Through("a"), type | 0644, 0),
                IsOk());
    for (std::string_view name : {"b", "c", "e"}) {
      ASSERT_THAT(BackingLinkat(DirFd::kCwd, Through("a"), DirFd::kCwd,
                                Through(name), 0),
                  IsOk());
      ExpectTheServers("a", "after a link");
    }
    ASSERT_OK_AND_ASSIGN(int64_t renames, NfsClientCalls("RENAME"));
    ASSERT_OK_AND_ASSIGN(int64_t removes, NfsClientCalls("REMOVE"));
    for (std::string_view name : {"a", "e", "c"}) {
      ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through(name), 0), IsOk());
      std::string when = absl::StrCat("after the removal of ", name);
      ExpectTheServers("b", when);
      ExpectTheServers("", when);
    }
    EXPECT_THAT(Names(), IsOkAndHolds(testing::ElementsAre("b")));
    // The last name, and nothing of the file after it.
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("b"), 0), IsOk());
    ExpectTheServers("", "after the last removal");
    EXPECT_THAT(Names(), IsOkAndHolds(testing::IsEmpty()));
    // One request for each, and a rename of the last to a hidden name.
    EXPECT_THAT(NfsClientCalls("REMOVE"), IsOkAndHolds(removes + 4));
    EXPECT_THAT(NfsClientCalls("RENAME"), IsOkAndHolds(renames + 1));
  }
}

void NfsRemovalTest::ExpectRenamesAsTheServer() {
  for (std::string_view name : {"old", "new", "over"}) {
    // Not by an open for writing, after which dcfs holds the file.
    ASSERT_THAT(BackingMknodat(DirFd::kCwd, Through(name), S_IFREG | 0644, 0),
                IsOk());
  }
  ASSERT_THAT(BackingLinkat(DirFd::kCwd, Through("old"), DirFd::kCwd,
                            Through("old2"), 0),
              IsOk());
  ExpectTheServers("new", "before");
  ExpectTheServers("over", "before");
  ASSERT_OK_AND_ASSIGN(int64_t renames, NfsClientCalls("RENAME"));
  // Over one of two names, and over an only one.
  ASSERT_THAT(BackingRenameat2(DirFd::kCwd, Through("new"), DirFd::kCwd,
                               Through("old2"), 0),
              IsOk());
  ExpectTheServers("old", "after a rename over its other name");
  ExpectTheServers("", "after a rename over one of two names");
  ASSERT_THAT(BackingRenameat2(DirFd::kCwd, Through("old2"), DirFd::kCwd,
                               Through("over"), 0),
              IsOk());
  ExpectTheServers("over", "after a rename over it");
  ExpectTheServers("", "after a rename over an only name");
  EXPECT_THAT(NfsClientCalls("RENAME"), IsOkAndHolds(renames + 2));
  EXPECT_THAT(Names(), IsOkAndHolds(testing::ElementsAre("old", "over")));
}

// An xattr that is not there, of a file whose xattrs dcfs knows, is what the
// client says of it.
void NfsRemovalTest::ExpectNoXattrAsTheClient() {
  ASSERT_THAT(BackingMknodat(DirFd::kCwd, Through("f"), S_IFREG | 0644, 0),
              IsOk());
  for (std::string_view name :
       {"user.none", "trusted.none", "security.capability"}) {
    auto ask = [name](const std::string &path) {
      return StatusToErrno(BackingGetxattr(path, name, nullptr, 0).status());
    };
    EXPECT_EQ(ask(Through("f")), ask(absl::StrCat(Outside(kNfs), "/d/f")))
        << name;
  }
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("f"), 0), IsOk());
}

// Files that were open for writing, and are closed, go as any other: by a
// hidden name and with no .nfs name, so their directory goes too.
void NfsRemovalTest::ExpectWrittenFilesAsTheServer() {
  auto write = [](std::string_view name, std::string_view text) {
    return WriteFile(Through(name), text);
  };
  ASSERT_OK_AND_ASSIGN(int64_t renames, NfsClientCalls("RENAME"));
  ASSERT_THAT(Mkdir(Through("sub")), IsOk());
  for (std::string_view text : {"", "text"}) {  // `touch`, and a write
    ASSERT_THAT(write("sub/x", text), IsOk());
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("sub/x"), 0), IsOk());
    ExpectTheServers("sub", absl::StrCat("after '", text, "' went"));
  }
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, Through("sub"), AT_REMOVEDIR),
              IsOk());
  ExpectTheServers("", "after the directory went");

  // One of two names, and a rename over a written file.
  ASSERT_THAT(write("one", "one"), IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::kCwd, Through("one"), DirFd::kCwd,
                            Through("two"), 0),
              IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("two"), 0), IsOk());
  ExpectTheClientsWithOneName("one", "after its other name went");
  // sub/x twice, and "two".
  EXPECT_THAT(NfsClientCalls("RENAME"), IsOkAndHolds(renames + 3));
  ASSERT_THAT(write("over", "over"), IsOk());
  ASSERT_THAT(BackingRenameat2(DirFd::kCwd, Through("one"), DirFd::kCwd,
                               Through("over"), 0),
              IsOk());
  EXPECT_THAT(NfsClientCalls("RENAME"), IsOkAndHolds(renames + 4));
  ExpectTheClientsWithOneName("over", "after a rename over it");
  ExpectTheServers("", "after a rename over a written file");
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("over"), 0), IsOk());
}

// A file that a program writes to as its name goes, its only one or not: the
// hidden name keeps nobody from removing the directory.
void NfsRemovalTest::ExpectNothingLeftOfFilesRemovedWhileOpen() {
  for (bool other_name : {false, true}) {
    ASSERT_THAT(Mkdir(Through("sub")), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::kCwd, Through("sub/x"),
                                       O_WRONLY | O_CREAT | O_CLOEXEC, 0644));
    if (other_name) {
      ASSERT_THAT(BackingLinkat(DirFd::kCwd, Through("sub/x"), DirFd::kCwd,
                                Through("other"), 0),
                  IsOk());
    }
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("sub/x"), 0), IsOk());
    EXPECT_THAT(BackingPwrite(fd, "text", 4, 0), IsOkAndHolds(4));
    ASSERT_THAT(fd.Close(), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, Through("sub"), AT_REMOVEDIR),
                IsOk())
        << (other_name ? "one of two names" : "the only name");
  }
  EXPECT_THAT(Stat(Through("other")), testing::HasSubstr("size=4"));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("other"), 0), IsOk());
}

// The same of a file that a program has mapped, and closed: dcfs hears neither
// of the mapping nor of its end, and keeps the hidden name. dcfs opens the file
// by the name that it has known longest, so that is the one to go; "new_name"
// was never there, as the cache keeps the place of a name that was.
void NfsRemovalTest::ExpectNothingLeftOfAFileRemovedWhileMapped() {
  constexpr size_t kLength = 4;
  ASSERT_THAT(Mkdir(Through("sub")), IsOk());
  ASSERT_THAT(WriteFile(Through("sub/x"), "text"), IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::kCwd, Through("sub/x"), DirFd::kCwd,
                            Through("new_name"), 0),
              IsOk());
  void *address = nullptr;
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::kCwd, Through("sub/x"), O_RDWR | O_CLOEXEC));
    ASSERT_OK_AND_ASSIGN(address, syscalls::mmap(nullptr, kLength, PROT_READ,
                                                 MAP_SHARED, fd, 0));
  }
  absl::Cleanup unmap = [&] {
    EXPECT_THAT(syscalls::munmap(address, kLength), IsOk());
  };
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("sub/x"), 0), IsOk());
  EXPECT_THAT(
      ListDirectory(OnServer("sub")),
      IsOkAndHolds(testing::ElementsAre(testing::StartsWith(kHiddenPrefix))));
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor again,
        BackingOpenat(DirFd::kCwd, Through("new_name"), O_WRONLY | O_CLOEXEC));
  }
  std::move(unmap).Invoke();
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, Through("sub"), AT_REMOVEDIR),
              IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("new_name"), 0), IsOk());
}

// chattr +i (`on`) or -i of `path`.
absl::Status SetImmutable(const std::string &path, bool on) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_CLOEXEC));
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
  absl::Status removed = BackingUnlinkat(DirFd::kCwd, Through("sub/x"), 0);
  ASSERT_THAT(SetImmutable(OnServer("sub"), false), IsOk());
  EXPECT_EQ(StatusToErrno(removed), EPERM) << removed;
  ExpectTheClients("sub/x", "after a removal that the server refused");
  ASSERT_THAT(WriteFile(Through("sub/x"), "longer text"), IsOk());
  ExpectTheClients("sub/x", "after another write");
  ASSERT_THAT(DropCaches(Outside(kSrc)), IsOk());
  ExpectTheClients("sub/x", "after the kernel forgot it");
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, Through("sub/x"), 0), IsOk());
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, Through("sub"), AT_REMOVEDIR),
              IsOk());
}

// The requests by which the client asks for attributes.
int64_t Questions() {
  int64_t questions = 0;
  for (std::string_view op :
       {"GETATTR", "LOOKUP", "ACCESS", "OPEN", "OPEN_NOATTR"}) {
    absl::StatusOr<int64_t> calls = NfsClientCalls(op);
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
  ASSERT_OK_AND_ASSIGN(int64_t opens, NfsClientCalls("OPEN"));
  ASSERT_THAT(DropCaches(Outside(kSrc)), IsOk());
  // The kernel hands the daemon at least two FORGETs for each other request
  // (fs/fuse/dev.c:fuse_dev_do_read), so this many see all of them served.
  ASSERT_OK_AND_ASSIGN(FileDescriptor mount,
                       BackingOpenat(DirFd::kCwd, Outside(kMnt),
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
  EXPECT_THAT(NfsClientCalls("OPEN"), IsOkAndHolds(opens));
}

// The removal of a file that a program has open renames it, which nobody is
// told, and the server moves the directory's times once more when the hidden
// name goes, after the program's close. They are given back.
void NfsRemovalTest::ExpectTheTimeAfterAnOpenFile() {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, Through("open"),
                                     O_WRONLY | O_CREAT | O_CLOEXEC, 0644));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before, Names());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("open"), 0), IsOk());
  EXPECT_THAT(
      Names(),
      IsOkAndHolds(testing::Contains(testing::StartsWith(kHiddenPrefix))));
  EXPECT_THAT(ListDirectory(Through("")),
              IsOkAndHolds(testing::Each(
                  testing::Not(testing::StartsWith(kHiddenPrefix)))));
  ASSERT_OK_AND_ASSIGN(struct stat renamed,
                       BackingFstatat(DirFd::kCwd, OnServer("")));
  ExpectTheServers("", "after an open file was renamed");
  ASSERT_THAT(WaitForTheClockPast(Outside(kClock), renamed.st_mtim), IsOk());
  ASSERT_THAT(fd.Close(), IsOk());
  // dcfs sends the REMOVE once the kernel has forgotten the file.
  while (true) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, Names());
    if (names.size() < before.size()) break;
  }
  ExpectTheServers("", "after the hidden name went");
  EXPECT_THAT(Stat(Through("")), testing::HasSubstr(absl::StrFormat(
                                     "mtime=%d.%09d", renamed.st_mtim.tv_sec,
                                     renamed.st_mtim.tv_nsec)));
}

// How a file that a program has open loses its names, at `path`; each step's
// name and what it does.
struct Removal {
  std::string_view name;
  absl::FunctionRef<absl::Status(const std::string &path)> prepare;
  std::vector<absl::FunctionRef<absl::Status(const std::string &path)>> steps;
  // Added to `path` for the name that is opened.
  std::string_view opened = {};
  // What is seen through dcfs: what a local file system shows. The client
  // itself counts the .nfs name as a link.
  std::string_view through;
};

// What a program sees of the file that it has open, and how many .nfs names the
// server has: read, link count and size after each step of `removal`.
absl::StatusOr<std::string> SeenOfAnOpenFile(const Removal &removal,
                                             const std::string &path) {
  auto silly = []() -> absl::StatusOr<int64_t> {
    ASSIGN_OR_RETURN(std::vector<std::string> names,
                     ListDirectory(absl::StrCat(Outside(kSrc), "/d")));
    return absl::c_count_if(names, [](const std::string &name) {
      return name.starts_with(".nfs");
    });
  };
  RETURN_IF_ERROR(WriteFile(path, "text"));
  RETURN_IF_ERROR(removal.prepare(path));
  // Neither the kernel above dcfs nor the client has a dentry of the file:
  // twice, as the first lets go of what the second then drops.
  RETURN_IF_ERROR(DropCaches(Outside(kSrc)));
  RETURN_IF_ERROR(DropCaches(Outside(kSrc)));
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, absl::StrCat(path, removal.opened),
                    O_RDONLY | O_CLOEXEC));
  ASSIGN_OR_RETURN(FileHandle handle, FileHandle::FromFd(fd));
  std::string seen;
  for (const auto &step : removal.steps) {
    RETURN_IF_ERROR(step(path));
    constexpr size_t kMoreThanTheText = 8;
    std::string text(kMoreThanTheText, '\0');
    absl::StatusOr<size_t> size = BackingPread(fd, text.data(), text.size(), 0);
    absl::StrAppend(
        &seen, size.ok() ? text.substr(0, *size) : size.status().ToString());
    absl::StatusOr<struct stat> st = BackingFstat(fd);
    ASSIGN_OR_RETURN(int64_t left, silly());
    absl::StrAppend(
        &seen, " nlink=",
        st.ok() ? absl::StrCat(st->st_nlink) : st.status().ToString(),
        " .nfs=", left, "; ");
  }
  RETURN_IF_ERROR(fd.Close());
  for (int64_t left = 1; left != 0;) {
    ASSIGN_OR_RETURN(left, silly());
  }
  // The file is gone, and its handle says so.
  ASSIGN_OR_RETURN(FileDescriptor mount,
                   BackingOpenat(DirFd::kCwd, path.substr(0, path.find("/d/")),
                                 O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  absl::StrAppend(&seen, "errno ",
                  StatusToErrno(handle.OpenOn(mount, O_RDONLY).status()));
  return seen;
}

// A program that has a file open keeps it, whatever becomes of its names,
// though nobody had a dentry of it when it was opened, and sees no link that is
// not there.
void NfsRemovalTest::ExpectOpenFilesToStay() {
  auto nothing = [](const std::string &) { return absl::OkStatus(); };
  auto unlink = [](const std::string &path) {
    return BackingUnlinkat(DirFd::kCwd, path, 0);
  };
  auto unlink_other = [](const std::string &path) {
    return BackingUnlinkat(DirFd::kCwd, absl::StrCat(path, ".2"), 0);
  };
  auto link_other = [](const std::string &path) {
    return BackingLinkat(DirFd::kCwd, path, DirFd::kCwd,
                         absl::StrCat(path, ".2"), 0);
  };
  auto rename = [](const std::string &path) {
    return BackingRenameat2(DirFd::kCwd, path, DirFd::kCwd,
                            absl::StrCat(path, ".2"), 0);
  };
  auto make_other = [](const std::string &path) {
    return WriteFile(absl::StrCat(path, ".2"), "other");
  };
  auto replace = [](const std::string &path) {
    return BackingRenameat2(DirFd::kCwd, absl::StrCat(path, ".2"), DirFd::kCwd,
                            path, 0);
  };
  constexpr std::string_view kOneStep = "text nlink=0 .nfs=0; errno 116";
  constexpr std::string_view kTwoSteps =
      "text nlink=1 .nfs=0; text nlink=0 .nfs=0; errno 116";
  Removal removals[] = {
      {.name = "unlinked",
       .prepare = nothing,
       .steps = {unlink},
       .through = kOneStep},
      {.name = "renamed",
       .prepare = nothing,
       .steps = {rename, unlink_other},
       .through = kTwoSteps},
      {.name = "first",
       .prepare = link_other,
       .steps = {unlink, unlink_other},
       .through = kTwoSteps},
      {.name = "second",
       .prepare = link_other,
       .steps = {unlink_other, unlink},
       .through = kTwoSteps},
      {.name = "replaced",
       .prepare = make_other,
       .steps = {replace},
       .through = kOneStep},
      {.name = "by_the_other",
       .prepare = link_other,
       .steps = {unlink_other, unlink},
       .opened = ".2",
       .through = kTwoSteps},
  };
  for (const Removal &removal : removals) {
    ASSERT_OK_AND_ASSIGN(
        std::string native,
        SeenOfAnOpenFile(
            removal, absl::StrCat(Outside(kNfs), "/d/native_", removal.name)));
    ASSERT_OK_AND_ASSIGN(std::string through,
                         SeenOfAnOpenFile(removal, Through(removal.name)));
    EXPECT_NE(native, removal.through) << removal.name;
    EXPECT_EQ(through, removal.through) << removal.name;
  }
}

// A program that has a file by O_PATH alone, of which dcfs hears nothing, keeps
// it too.
void NfsRemovalTest::ExpectAFileHeldByItsPathToStay() {
  ASSERT_THAT(WriteFile(Through("path_only"), "text"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::kCwd, Through("path_only"), O_PATH | O_CLOEXEC));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("path_only"), 0), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat removed, BackingFstat(held));
  EXPECT_EQ(removed.st_nlink, 0);
  EXPECT_THAT(ReadFileToString(ProcFdPath(held)), IsOkAndHolds("text"));
}

// A file with a name in each of two directories is open by the second. dcfs has
// it open by the first, and when that is removed its directory can be too,
// though the program still has the file, as natively (row F3138).
void NfsRemovalTest::ExpectAnotherNamesDirectoryToGo() {
  constexpr std::string_view kText = "text";
  std::string natively = absl::StrCat(Outside(kNfs), "/d/native_");
  for (const std::string &path : {natively, Through("")}) {
    SCOPED_TRACE(path);
    std::string first = absl::StrCat(path, "first");
    std::string second = absl::StrCat(path, "second");
    ASSERT_THAT(Mkdir(first), IsOk());
    ASSERT_THAT(Mkdir(second), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(first, "/a"), kText), IsOk());
    ASSERT_THAT(BackingLinkat(DirFd::kCwd, absl::StrCat(first, "/a"),
                              DirFd::kCwd, absl::StrCat(second, "/b"), 0),
                IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::kCwd, absl::StrCat(second, "/b"),
                                       O_RDONLY | O_CLOEXEC));
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, absl::StrCat(first, "/a"), 0),
                IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, first, AT_REMOVEDIR), IsOk());
    std::string text(kText.size(), '\0');
    EXPECT_THAT(BackingPread(fd, text.data(), text.size(), 0),
                IsOkAndHolds(text.size()));
    EXPECT_EQ(text, kText);
  }
}

// How a file is used before the removal of its name, by a program that has the
// descriptor from then until after it, and whether the name goes.
struct Use {
  std::string_view name;
  absl::FunctionRef<absl::StatusOr<FileDescriptor>(const std::string &path)>
      use;
  bool goes = true;
};

// Removes the name of a file that the server refuses to rename, in the
// directory `through` of dcfs's mount, by an unlink or (`replaced`) by a rename
// over it.
void ExpectTheNameToGoAsItMay(const std::string &through, const Use &use,
                              bool replaced) {
  SCOPED_TRACE(use.name);
  std::string path = absl::StrCat(through, "/", use.name);
  std::string newer = absl::StrCat(through, "/newer");
  if (replaced) ASSERT_THAT(WriteFile(newer, "newer"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held, use.use(path));
  absl::Status removed =
      replaced ? BackingRenameat2(DirFd::kCwd, newer, DirFd::kCwd, path, 0)
               : BackingUnlinkat(DirFd::kCwd, path, 0);
  if (!use.goes) {
    // The client's own answers
    // (NfsParentTest.AParentThatHandsAnotherProjectDownRefusesAFileOfExt4,
    // NfsFactsTest.ARemovalOnAFullDisk).
    EXPECT_EQ(StatusToErrno(removed), replaced ? ETXTBSY : EXDEV) << removed;
    EXPECT_THAT(ReadFileToString(path), IsOkAndHolds("text"));
    return;
  }
  EXPECT_THAT(removed, IsOk());
  if (replaced) {
    EXPECT_THAT(ReadFileToString(path), IsOkAndHolds("newer"));
  } else {
    EXPECT_THAT(Stat(path), testing::HasSubstr("No such file"));
  }
}

// The server refuses to rename a file within a directory that hands down a
// project which the file, being older, does not have. So a removal of its name
// ends as the client's own only if dcfs has let go of the file before it
// (row F3208): the client would rename a file that dcfs holds.
void NfsRemovalTest::ExpectAFileOfAnotherProjectToGo() {
  // Any project.
  constexpr uint32_t kProject = 7;
  auto open_file = [](const std::string &path, int flags) {
    return BackingOpenat(DirFd::kCwd, path, flags | O_CLOEXEC);
  };
  auto unused = [](const std::string &) -> absl::StatusOr<FileDescriptor> {
    return FileDescriptor();
  };
  auto written =
      [&](const std::string &path) -> absl::StatusOr<FileDescriptor> {
    ASSIGN_OR_RETURN(FileDescriptor fd, open_file(path, O_WRONLY));
    EXPECT_THAT(BackingPwrite(fd, "TEXT", 4, 0), IsOkAndHolds(4));
    RETURN_IF_ERROR(fd.Close());
    return FileDescriptor();
  };
  auto read = [&](const std::string &path) -> absl::StatusOr<FileDescriptor> {
    EXPECT_THAT(ReadFileToString(path), IsOkAndHolds("text"));
    return FileDescriptor();
  };
  auto by_path = [&](const std::string &path) {
    return open_file(path, O_PATH);
  };
  // Its last close leaves the file with the O_PATH holder.
  auto written_and_by_path =
      [&](const std::string &path) -> absl::StatusOr<FileDescriptor> {
    ASSIGN_OR_RETURN(FileDescriptor held, open_file(path, O_PATH));
    RETURN_IF_ERROR(written(path).status());
    return held;
  };
  auto open = [&](const std::string &path) {
    return open_file(path, O_RDONLY);
  };
  Use uses[] = {
      {.name = "unused", .use = unused},
      {.name = "written", .use = written},
      {.name = "read", .use = read},
      {.name = "by_path", .use = by_path},
      {.name = "written_and_by_path", .use = written_and_by_path},
      {.name = "open", .use = open, .goes = false},
  };
  for (std::string directory : {"older", "older_replaced"}) {
    SCOPED_TRACE(directory);
    std::string through = Through(directory);
    ASSERT_THAT(Mkdir(through), IsOk());
    for (const Use &use : uses) {
      ASSERT_THAT(WriteFile(absl::StrCat(through, "/", use.name), "text"),
                  IsOk());
    }
    ASSERT_THAT(SetProject(OnServer(directory), kProject), IsOk());
    ASSERT_THAT(DropCaches(Outside(kSrc)), IsOk());
    for (const Use &use : uses) {
      ExpectTheNameToGoAsItMay(through, use, directory == "older_replaced");
      ExpectTheServers(directory, absl::StrCat("after ", use.name));
    }
    EXPECT_THAT(
        ListDirectory(OnServer(directory)),
        IsOkAndHolds(testing::Each(testing::Not(testing::StartsWith(".")))));
  }
}

// dcfs is killed while programs have files open on its mount, which stays,
// dead. The next run knows the hidden name of the file that was removed before,
// and tells no program of it (row F3215). A file that then loses the name by
// which a program of the dead mount has it open has one link from then on,
// whatever name keeps it for that program (row F3135).
void NfsRemovalTest::ExpectAStartAfterACrashToFindWhatIsLeft() {
  constexpr std::string_view kText = "text";
  ASSERT_THAT(Mkdir(Through("left")), IsOk());
  ASSERT_THAT(WriteFile(Through("left/removed"), kText), IsOk());
  ASSERT_THAT(WriteFile(Through("left/linked"), kText), IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::kCwd, Through("left/linked"), DirFd::kCwd,
                            Through("other_name"), 0),
              IsOk());
  std::vector<FileDescriptor> programs;
  for (std::string_view name : {"left/removed", "left/linked"}) {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::kCwd, Through(name), O_RDONLY | O_CLOEXEC));
    programs.push_back(std::move(fd));
  }
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("left/removed"), 0), IsOk());
  std::string before = Stat(OnServer("left"));
  ASSERT_THAT(mount_->Die(), IsOk());
  ASSERT_THAT(BackingUmount2(Outside(kMnt), MNT_DETACH), IsOk());
  ASSERT_OK_AND_ASSIGN(
      mount_, InProcessMount::Start(Outside(kNfs), Outside(kMnt), kDatabase));

  EXPECT_THAT(ListDirectory(Through("left")),
              IsOkAndHolds(testing::ElementsAre("linked")));
  EXPECT_THAT(ListDirectory(OnServer("left")),
              IsOkAndHolds(testing::UnorderedElementsAre(
                  "linked", testing::StartsWith(kHiddenPrefix))));
  EXPECT_EQ(Stat(Through("left")), before);
  EXPECT_THAT(Stat(Through("other_name")), testing::StartsWith("nlink=2 "));

  ASSERT_OK_AND_ASSIGN(struct stat changed,
                       BackingFstatat(DirFd::kCwd, OnServer("left")));
  ASSERT_THAT(WaitForTheClockPast(Outside(kClock), changed.st_mtim), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Through("left/linked"), 0), IsOk());
  EXPECT_THAT(ListDirectory(Through("left")), IsOkAndHolds(testing::IsEmpty()));
  EXPECT_THAT(Stat(Through("other_name")), testing::StartsWith("nlink=1 "));
  // All but the change time, which moves as the hidden name goes.
  std::string after = Stat(Through("left"));
  after.resize(after.find("ctime="));
  EXPECT_THAT(before, testing::Not(testing::StartsWith(after)));
  for (const FileDescriptor &fd : programs) {
    std::string text(kText.size(), '\0');
    EXPECT_THAT(BackingPread(fd, text.data(), text.size(), 0),
                IsOkAndHolds(text.size()));
    EXPECT_EQ(text, kText);
  }

  ASSERT_OK_AND_ASSIGN(changed, BackingFstatat(DirFd::kCwd, OnServer("left")));
  ASSERT_THAT(WaitForTheClockPast(Outside(kClock), changed.st_mtim), IsOk());
  programs.clear();
  // The dead mount goes with its last file, which dcfs sees at a request. The
  // name of the file that has another waits for a program's change here, as
  // its removal would move the directory's times.
  while (true) {
    ASSERT_THAT(ListDirectory(Through("left")), IsOk());
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                         ListDirectory(OnServer("left")));
    if (names.size() == 1) break;
  }
  ExpectTheServers("left", "after the dead mount went");
  EXPECT_THAT(Stat(Through("left")), testing::StartsWith(after));
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, Through("left"), AT_REMOVEDIR),
              IsOk());
  // The kernel knows the file yet, so the hidden name moved up.
  ExpectTheClientsWithOneName("other_name", "after its directory went");
}

// Its attributes the client keeps for as long as the test runs, so that no
// request is made for their age.
void NfsRemovalTest::MountKept() {
  ASSERT_THAT(
      InDebian(Command("/bin/mount",
                       NfsMountArgs(NfsClientVersion::kV42, "127.0.0.1:/",
                                    kKept, "nosharecache,actimeo=86400"))),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      mount_,
      InProcessMount::Start(Outside(kKept), Outside(kMnt), "/cache/kept.db"));
}

void NfsRemovalTest::UnmountKept() {
  ASSERT_THAT(mount_->Stop(), IsOk());
  ASSERT_THAT(InDebian({"/bin/umount", std::string(kKept)}), IsOk());
}

// Opening a file by its name asks the server no more than the client itself
// does where dcfs has just listed the directory; where the client remembers
// nothing of it, one LOOKUP more for each file.
void NfsRemovalTest::ExpectAnOpenToAskLittle() {
  ASSERT_THAT(mount_->Stop(), IsOk());
  ASSERT_THAT(Mkdir(Outside(kKept)), IsOk());
  ASSERT_NO_FATAL_FAILURE(MountKept());
  // What the open of each file but the first asks: that one finds the
  // directory.
  auto asked_by_opens = [](const std::string &dir) {
    std::vector<int64_t> asked;
    for (int i = 0; i < kListedFiles; ++i) {
      int64_t before = Questions();
      EXPECT_THAT(BackingOpenat(DirFd::kCwd, absl::StrCat(dir, "/", i),
                                O_RDONLY | O_CLOEXEC),
                  IsOk());
      if (i > 0) asked.push_back(Questions() - before);
    }
    return asked;
  };
  std::string natively = absl::StrCat(Outside(kKept), "/by_client");
  std::string through = absl::StrCat(Outside(kMnt), "/by_dcfs");
  for (const std::string &dir : {natively, through}) {
    ASSERT_THAT(ListDirectory(dir), IsOk());
    EXPECT_THAT(asked_by_opens(dir), testing::Each(1)) << dir;
  }
  // The client forgets by an unmount, which returns its delegations before it
  // ends. DropCaches, here or earlier, has nfsd ask for them back, at any time
  // after (fs/nfsd/nfs4state.c:deleg_reaper, v7.3), and without one the second
  // open that the kernel's passthrough makes of a file is a request too.
  ASSERT_NO_FATAL_FAILURE(UnmountKept());
  ASSERT_NO_FATAL_FAILURE(MountKept());
  EXPECT_THAT(asked_by_opens(natively), testing::Each(1));
  EXPECT_THAT(asked_by_opens(through), testing::Each(2));
  EXPECT_THAT(NoRecallYet(), IsOk());
  // The mount of the other checks again.
  ASSERT_NO_FATAL_FAILURE(UnmountKept());
  ASSERT_OK_AND_ASSIGN(
      mount_, InProcessMount::Start(Outside(kNfs), Outside(kMnt), kDatabase));
}

TEST_F(NfsRemovalTest, WhatIsLeftIsTheServers) {
  ASSERT_NO_FATAL_FAILURE(ExpectAnOpenToAskLittle());
  ExpectUnlinksAsTheServer();
  ExpectNoXattrAsTheClient();
  ExpectWrittenFilesAsTheServer();
  ExpectNothingLeftOfFilesRemovedWhileOpen();
  ExpectNothingLeftOfAFileRemovedWhileMapped();
  ExpectAFileThatCannotBeRemovedToStay();
  ExpectRenamesAsTheServer();
  ExpectTheTimeAfterAnOpenFile();
  ExpectForgottenFilesToBeKnown();
  ExpectOpenFilesToStay();
  ExpectAFileHeldByItsPathToStay();
  ExpectAnotherNamesDirectoryToGo();
  ExpectAFileOfAnotherProjectToGo();
  ExpectAStartAfterACrashToFindWhatIsLeft();
}

}  // namespace
}  // namespace dcfs
