// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// copy_file_range, reflinks, the forwarded ioctls and O_TMPFILE through dcfs,
// each compared with the backing filesystem's own, in a directory beside
// SOURCE. dcfs passes copy_file_range on, so a copy shares its extents where
// the filesystem's own copy does. The comments name the checks of the shell
// script this replaced.
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fscrypt.h>
#include <linux/magic.h>
#include <sys/statfs.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ContainsRegex;
using ::testing::Gt;
using ::testing::ResultOf;

// Enough for an extent that a filesystem can share.
constexpr size_t kCopiedBytes = size_t{1} << 20U;

absl::StatusOr<FileDescriptor> OpenToRead(const std::string &path) {
  return BackingOpenat(DirFd::kCwd, path, O_RDONLY);
}
absl::StatusOr<FileDescriptor> OpenNew(const std::string &path) {
  constexpr mode_t kMode = 0644;
  return BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | O_EXCL, kMode);
}
absl::Status Append(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_APPEND));
  return BackingWrite(file, "x", 1).status();
}

// copy_file_range(2) of all of `from` into the new file `to`.
absl::Status Copy(const std::string &from, const std::string &to) {
  ASSIGN_OR_RETURN(FileDescriptor in, OpenToRead(from));
  ASSIGN_OR_RETURN(FileDescriptor out, OpenNew(to));
  off_t done = 0;
  while (true) {
    ASSIGN_OR_RETURN(
        size_t n, BackingCopyFileRange(in, done, out, done, kCopiedBytes, 0));
    if (n == 0) return BackingFsync(out);
    done += static_cast<off_t>(n);
  }
}

// What testutil prints for `arguments`: "shared=<n> extents=<n>", for the
// extents that a file has, or "ERR <errno>".
absl::StatusOr<std::string> Testutil(std::vector<std::string> arguments) {
  arguments.insert(arguments.begin(), "testutil");
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram("/test/data/testutil", arguments,
                                              Capture::kOutput));
  return run.output;
}

absl::StatusOr<int> Flags(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file, OpenToRead(path));
  int flags = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(file, &flags).status());
  return flags;
}
absl::Status SetFlags(const std::string &path, int flags) {
  ASSIGN_OR_RETURN(FileDescriptor file, OpenToRead(path));
  return BackingIoctl<FS_IOC_SETFLAGS>(file, &flags).status();
}

// What lsattr(1), and lsattr -p and -v, ask of a file.
absl::StatusOr<std::string> Attributes(const std::string &path) {
  ASSIGN_OR_RETURN(int flags, Flags(path));
  ASSIGN_OR_RETURN(FileDescriptor file, OpenToRead(path));
  struct fsxattr extended = {};
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_FSGETXATTR>(file, &extended).status());
  return absl::StrCat(
      "flags=", absl::Hex(flags), " xflags=", absl::Hex(extended.fsx_xflags),
      " extsize=", extended.fsx_extsize, " project=", extended.fsx_projid);
}
absl::StatusOr<uint32_t> Version(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file, OpenToRead(path));
  uint32_t version = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETVERSION>(file, &version).status());
  return version;
}

absl::StatusOr<struct stat> Stat(const std::string &path) {
  return BackingFstatat(DirFd::kCwd, path);
}

// A way to give a file made by O_TMPFILE a name.
enum class Naming { kEmptyPath, kProc, kExclusive, kNone };

// Makes an unnamed file in `directory`, writes to it and names it `name`
// twice: what each step answers.
absl::StatusOr<std::string> UseUnnamedFile(const std::string &directory,
                                           std::string_view name, Naming how) {
  constexpr mode_t kMode = 0640;
  int exclusive = how == Naming::kExclusive ? O_EXCL : 0;
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, directory,
                                 O_TMPFILE | O_RDWR | exclusive, kMode));
  std::string path = absl::StrCat(directory, "/", name);
  RETURN_IF_ERROR(BackingWrite(file, "tmp", 3).status());
  auto link = [&] {
    return StatusToErrno(
        BackingLinkat(file, "", DirFd::kCwd, path, AT_EMPTY_PATH));
  };
  ASSIGN_OR_RETURN(struct stat unnamed, BackingFstat(file));
  std::string told = absl::StrCat("links=", unnamed.st_nlink,
                                  " mode=", absl::Hex(unnamed.st_mode));
  if (how == Naming::kProc) {
    absl::StrAppend(
        &told, " link=",
        StatusToErrno(BackingLinkat(DirFd::kCwd, ProcFdPath(file), DirFd::kCwd,
                                    path, AT_SYMLINK_FOLLOW)));
  } else if (how != Naming::kNone) {
    absl::StrAppend(&told, " link=", link());
  }
  ASSIGN_OR_RETURN(struct stat linked, BackingFstat(file));
  absl::StrAppend(&told, " links=", linked.st_nlink, " again=", link());
  RETURN_IF_ERROR(file.Close());
  absl::StatusOr<struct stat> named = Stat(path);
  absl::StrAppend(&told, " named=", StatusToErrno(named.status()));
  if (named.ok()) {
    absl::StrAppend(&told, " size=", named->st_size, " links=", named->st_nlink,
                    " mode=", absl::Hex(named->st_mode));
  }
  return told;
}

class CopyTest : public ::testing::Test {
 protected:
  // SOURCE is beside_/src: the rest of beside_ is the filesystem's own.
  void SetUp() override {
    ASSERT_THAT(Mkdir(beside_), IsOk());
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_OK_AND_ASSIGN(
        mount_, StartDcfsMount({.source = source_,
                                .mountpoint = "/mnt",
                                .cache_db = absl::StrCat("/cache/", name_)}));
    ASSERT_OK_AND_ASSIGN(daemon_.pid, mount_->Running());
  }

  // warm-metadata-vdb: whatever the test did, what it left is cached.
  void TearDown() override {
    if (mount_ == nullptr) return;
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> listed, ListTree("/mnt"));
    ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
    ASSERT_THAT(WaitForForgets(daemon_), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    EXPECT_THAT(ListTree("/mnt"), IsOkAndHolds(listed));
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
    EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  std::string Beside(std::string_view name) const {
    return absl::StrCat(beside_, "/", name);
  }
  std::string Src(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
  }
  static std::string Mnt(std::string_view name) {
    return absl::StrCat("/mnt/", name);
  }

  // dcfs serves the attributes that the backing file has.
  void ExpectSameTimesAndSize(std::string_view name) const {
    ASSERT_OK_AND_ASSIGN(struct stat served, Stat(Mnt(name)));
    ASSERT_OK_AND_ASSIGN(struct stat backing, Stat(Src(name)));
    EXPECT_EQ(served.st_ino, backing.st_ino);
    EXPECT_EQ(served.st_size, backing.st_size);
    EXPECT_EQ(absl::TimeFromTimespec(served.st_mtim),
              absl::TimeFromTimespec(backing.st_mtim));
    EXPECT_EQ(absl::TimeFromTimespec(served.st_ctim),
              absl::TimeFromTimespec(backing.st_ctim));
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string beside_ = absl::StrCat(TestTmp(), "/", name_);
  std::string source_ = absl::StrCat(beside_, "/src");
  DaemonCounters daemon_ = {.counters = absl::StrCat("/tmp/", name_),
                            .mount = "/mnt"};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

// copy-file-range, -content, -shares-extents, -size, -mtime.
TEST_F(CopyTest, ACopySharesExtentsAsTheFilesystemsOwnDoes) {
  std::string data;
  data.reserve(kCopiedBytes);
  while (data.size() < kCopiedBytes) absl::StrAppend(&data, data.size(), "\n");
  ASSERT_THAT(WriteFile(Beside("data"), data), IsOk());
  ASSERT_THAT(Copy(Beside("data"), Beside("copy")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string extents,
                       Testutil({"shared-extents", Beside("copy")}));
  ASSERT_OK_AND_ASSIGN(struct statfs filesystem, syscalls::statfs(source_));
  bool shares = filesystem.f_type != EXT4_SUPER_MAGIC;
  EXPECT_THAT(extents, ContainsRegex(shares ? "shared=[1-9]" : "shared=0"));

  ASSERT_THAT(WriteFile(Mnt("data"), data), IsOk());
  ASSERT_THAT(Copy(Mnt("data"), Mnt("copy")), IsOk());
  EXPECT_THAT(Testutil({"shared-extents", Src("copy")}), IsOkAndHolds(extents));
  ASSERT_OK_AND_ASSIGN(std::string copied, ReadFileToString(Src("copy")));
  EXPECT_TRUE(copied == data) << copied.size() << " bytes";
  ExpectSameTimesAndSize("copy");
}

// ficlone-eopnotsupp: the VFS answers it, FUSE having no remap_file_range.
TEST_F(CopyTest, AReflinkIsNotSupported) {
  ASSERT_THAT(WriteFile(Mnt("data"), "data"), IsOk());
  EXPECT_THAT(Testutil({"clone", Mnt("data"), Mnt("clone")}),
              IsOkAndHolds("ERR EOPNOTSUPP\n"));
}

// getflags, fsxattr, getversion, getflags-dir, ioctl-unknown-enotty.
TEST_F(CopyTest, AnInodesFlagsAreTheBackingOnes) {
  ASSERT_THAT(WriteFile(Mnt("file"), "plain"), IsOk());
  ASSERT_THAT(Mkdir(Mnt("directory")), IsOk());
  for (std::string_view name : {"file", "directory"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::string backing, Attributes(Src(name)));
    EXPECT_THAT(Attributes(Mnt(name)), IsOkAndHolds(backing));
  }
  ASSERT_OK_AND_ASSIGN(uint32_t version, Version(Src("file")));
  EXPECT_THAT(Version(Mnt("file")), IsOkAndHolds(version));
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, OpenToRead(Mnt("file")));
  struct fscrypt_policy_v1 policy = {};
  EXPECT_THAT(
      BackingIoctl(file, FS_IOC_GET_ENCRYPTION_POLICY, &policy).status(),
      ResultOf(StatusToErrno, ENOTTY));
}

// setflags-*, immutable-refuses-write, immutable-content, immutable-ctime,
// clearflags-backing, writable-again: chattr +i, then -i. The kernel keeps its
// cached attributes when it sets flags, so dcfs drops them: the change time is
// a later one than the stat before cached.
TEST_F(CopyTest, AnImmutableFileIsNotWritten) {
  ASSERT_THAT(WriteFile(Mnt("file"), "content"), IsOk());
  // The kernel caches nothing of a file written through dcfs until it has
  // forgotten it once.
  ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
  ASSERT_THAT(WaitForForgets(daemon_), IsOk());
  ASSERT_THAT(WaitOutEveryStamp(), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat before, Stat(Mnt("file")));
  ASSERT_OK_AND_ASSIGN(int flags, Flags(Mnt("file")));
  ASSERT_THAT(SetFlags(Mnt("file"), flags | FS_IMMUTABLE_FL), IsOk());
  // First: an open for writing drops them too.
  ExpectSameTimesAndSize("file");
  ASSERT_OK_AND_ASSIGN(struct stat after, Stat(Mnt("file")));
  EXPECT_THAT(absl::TimeFromTimespec(after.st_ctim),
              Gt(absl::TimeFromTimespec(before.st_ctim)));
  EXPECT_THAT(Flags(Src("file")), IsOkAndHolds(flags | FS_IMMUTABLE_FL));
  EXPECT_THAT(Flags(Mnt("file")), IsOkAndHolds(flags | FS_IMMUTABLE_FL));
  EXPECT_THAT(Append(Mnt("file")), ResultOf(StatusToErrno, EPERM));
  EXPECT_THAT(ReadFileToString(Src("file")), IsOkAndHolds("content"));

  ASSERT_THAT(SetFlags(Mnt("file"), flags), IsOk());
  EXPECT_THAT(Flags(Src("file")), IsOkAndHolds(flags));
  EXPECT_THAT(Append(Mnt("file")), IsOk());
}

// immutable-refuses-write-while-open, immutable-content-while-open: dcfs has
// the file open for the writer from before.
TEST_F(CopyTest, AnImmutableFileThatIsBeingWrittenTakesNoOtherWriter) {
  ASSERT_THAT(WriteFile(Mnt("file"), "held"), IsOk());
  ASSERT_OK_AND_ASSIGN(int flags, Flags(Mnt("file")));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor writer,
      BackingOpenat(DirFd::kCwd, Mnt("file"), O_WRONLY | O_APPEND));
  ASSERT_THAT(SetFlags(Mnt("file"), flags | FS_IMMUTABLE_FL), IsOk());
  EXPECT_THAT(Append(Mnt("file")), ResultOf(StatusToErrno, EPERM));
  EXPECT_THAT(ReadFileToString(Src("file")), IsOkAndHolds("held"));
  ASSERT_THAT(SetFlags(Mnt("file"), flags), IsOk());
}

// casefold-*: chattr +F of an empty directory. dcfs's cache tells names apart
// by case, so it refuses what the filesystem takes.
TEST_F(CopyTest, ADirectoryIsNotMadeCaseInsensitive) {
  ASSERT_OK_AND_ASSIGN(struct statfs filesystem, syscalls::statfs(source_));
  if (filesystem.f_type != EXT4_SUPER_MAGIC) {
    GTEST_SKIP() << "needs an ext4 casefold file system";
  }
  ASSERT_THAT(Mkdir(Beside("directory")), IsOk());
  ASSERT_OK_AND_ASSIGN(int own, Flags(Beside("directory")));
  ASSERT_THAT(SetFlags(Beside("directory"), own | FS_CASEFOLD_FL), IsOk());
  EXPECT_THAT(Flags(Beside("directory")), IsOkAndHolds(own | FS_CASEFOLD_FL));

  ASSERT_THAT(Mkdir(Mnt("directory")), IsOk());
  ASSERT_OK_AND_ASSIGN(int flags, Flags(Mnt("directory")));
  EXPECT_THAT(SetFlags(Mnt("directory"), flags | FS_CASEFOLD_FL),
              ResultOf(StatusToErrno, EOPNOTSUPP));
  EXPECT_THAT(Flags(Src("directory")), IsOkAndHolds(flags));
  // Another flag goes through.
  EXPECT_THAT(SetFlags(Mnt("directory"), flags | FS_NODUMP_FL), IsOk());
  EXPECT_THAT(Flags(Src("directory")), IsOkAndHolds(flags | FS_NODUMP_FL));
}

// tmpfile-*.
TEST_F(CopyTest, AnUnnamedFileIsNamedAsTheFilesystemNamesIt) {
  ASSERT_THAT(Mkdir(Beside("directory")), IsOk());
  ASSERT_THAT(Mkdir(Mnt("directory")), IsOk());
  struct Case {
    std::string_view name;
    Naming how;
  };
  for (const Case &c : {Case{.name = "empty", .how = Naming::kEmptyPath},
                        Case{.name = "proc", .how = Naming::kProc},
                        Case{.name = "exclusive", .how = Naming::kExclusive},
                        Case{.name = "none", .how = Naming::kNone}}) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(std::string backing,
                         UseUnnamedFile(Beside("directory"), c.name, c.how));
    EXPECT_THAT(UseUnnamedFile(Mnt("directory"), c.name, c.how),
                IsOkAndHolds(backing));
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       ListDirectory(Beside("directory")));
  EXPECT_THAT(ListDirectory(Src("directory")), IsOkAndHolds(names));
  EXPECT_THAT(ListDirectory(Mnt("directory")), IsOkAndHolds(names));
  ExpectSameTimesAndSize("directory");
  ExpectSameTimesAndSize("directory/empty");
}

}  // namespace
}  // namespace dcfs
