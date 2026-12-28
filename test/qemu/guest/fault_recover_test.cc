// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every operation of dcfs over a backing disk that fails (docs/design.md, "The
// write-through protocol", phases 2 and 3). The error goes back to the caller,
// the cache never says that the operation was done, and once the disk works
// again the same operation succeeds and dcfs serves what the backing filesystem
// has. fault_write_test and fault_lookup_test have single operations;
// test/qemu/README.md, "Fault injection", has the table of both.
//
// One target per backing filesystem; DCFS_BACKING_FSTYPE (BUILD.bazel) names
// it. DCFS_PIN_INODES is false in the one that lets btrfs meet a cold inode.
#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)
#include <sys/sysmacros.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/faulty_disks_test.h"
#include "test/qemu/guest/frozen_request.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_log.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AnyOf;
using ::testing::Ge;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kFstype = DCFS_BACKING_FSTYPE;
constexpr mode_t kOldMode = 0644;
constexpr mode_t kNewMode = 0600;
constexpr mode_t kPermissions = 07777;
constexpr size_t kPageSize = 4096;
// Files made before a test's tree, so that what the tree needs lies in metadata
// that is in no page the filesystem reads whole (a small btrfs tree is one
// leaf).
constexpr int kPaddingFiles = 6000;
// Files made before the link's target, whose inode is then alone in its block
// of the inode table (ext4: 16 to a block) and its cluster (xfs: 32): no other
// file that is held keeps it in memory.
constexpr int kFilesBeforeTheTarget = 33;

enum class Failure {
  kReads,
  // A block is written and fsynced first, and ext4 then works again with no
  // remount.
  kReadsAfterAnFsync,
  kWrites,
  kReadsAndWrites,
  kDeadDisk,
};

bool FailsReadsAlone(Failure failure) {
  return failure == Failure::kReads || failure == Failure::kReadsAfterAnFsync;
}

std::vector<Failure> FailuresOf(std::string_view fstype) {
  std::vector<Failure> all = {Failure::kReads, Failure::kWrites,
                              Failure::kReadsAndWrites, Failure::kDeadDisk};
  if (fstype == "ext4") all.push_back(Failure::kReadsAfterAnFsync);
  return all;
}

std::string_view FailureName(Failure failure) {
  switch (failure) {
    case Failure::kReads:
      return "Reads";
    case Failure::kReadsAfterAnFsync:
      return "ReadsAfterAnFsync";
    case Failure::kWrites:
      return "Writes";
    case Failure::kReadsAndWrites:
      return "ReadsAndWrites";
    case Failure::kDeadDisk:
      return "DeadDisk";
  }
}

// An outcome that is an error, and not one that says that an object is gone:
// each object that a test names is there.
auto IsAnError() { return Not(AnyOf("ok", "ENOENT", "ESTALE")); }

// The permissions of a file in octal, or the errno's name.
std::string ModeOf(const std::string &path) {
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  if (!st.ok()) return Outcome(st.status());
  return absl::StrFormat("%o", st->st_mode & kPermissions);
}

// The size of a file, or the errno's name.
std::string SizeOf(const std::string &path) {
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  if (!st.ok()) return Outcome(st.status());
  return absl::StrCat(st->st_size);
}

std::string FsyncOutcome(const std::string &path) {
  absl::StatusOr<FileDescriptor> file =
      BackingOpenat(DirFd::kCwd, path, O_RDONLY);
  return Outcome(file.ok() ? BackingFsync(*file) : file.status());
}

absl::Status SetUserXattr(const std::string &path) {
  constexpr std::array<uint8_t, 1> kValue = {'v'};
  return BackingSetxattr(path, "user.k", kValue, 0);
}

absl::Status HardLink(const std::string &target, const std::string &link) {
  return BackingLinkat(DirFd::Cwd(), target, DirFd::Cwd(), link, 0);
}

absl::StatusOr<std::string> UserXattr(const std::string &path) {
  std::array<char, 2> value = {};
  ASSIGN_OR_RETURN(size_t size,
                   BackingGetxattr(path, "user.k", value.data(), value.size()));
  return std::string(value.data(), size);
}

absl::Status Write(const std::string &path, int flags,
                   const std::string &bytes) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_WRONLY | flags));
  return BackingWrite(file, bytes.data(), bytes.size()).status();
}

std::string Quoted(std::string_view name) {
  return absl::StrCat("CAST('", name, "' AS BLOB)");
}

// Counts the rows that say that a name is there.
std::string PresentName(std::string_view name) {
  return absl::StrCat(
      "SELECT count(*) FROM dentries WHERE state = 'present' AND name = ",
      Quoted(name));
}

class FaultRecoverTest : public FaultyDisksTest,
                         public ::testing::WithParamInterface<Failure> {
 protected:
  FaultRecoverTest() : FaultyDisksTest(kFstype, /*ext4_on_error=*/"continue") {}

  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FaultyDisksTest::SetUp());
    ASSERT_THAT(MakePadding(), IsOk());
    ASSERT_THAT(MakeTree(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> paths, ListTree(Backing("")));
    for (const std::string &path : paths) {
      ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(path));
      inodes_[absl::StripPrefix(path, Backing(""))] = st.st_ino;
    }
    // Mounted afresh, as ext4 keeps in memory what its journal has and the disk
    // does not have in its place yet.
    ASSERT_THAT(UnmountDisks(), IsOk());
    ASSERT_THAT(MountDisks(), IsOk());
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_NO_FATAL_FAILURE(StartCounted());
    ASSERT_NO_FATAL_FAILURE(LearnTheTree());
  }

  void TearDown() override {
    Release();
    FaultyDisksTest::TearDown();
    if (!pins_inodes_) TellTheHostOfTheWarning();
  }

  // The host tolerates the kernel's warning only in a guest that says this.
  static void TellTheHostOfTheWarning() {
    ASSERT_OK_AND_ASSIGN(std::string log, KernelLog());
    for (std::string_view line : absl::StrSplit(log, '\n')) {
      if (absl::StrContains(line, "WARNING: ") &&
          absl::StrContains(line, "btrfs_destroy_inode")) {
        absl::PrintF("  would FAIL (kernel: %s)\n", line);
        return;
      }
    }
  }

  // Outside the served source, and for every test of the guest.
  static absl::Status MakePadding() {
    std::string padding = absl::StrCat(kFaultySource, "/pad");
    if (Lookup(padding) == "ok") return absl::OkStatus();
    RETURN_IF_ERROR(Mkdir(padding));
    for (int i = 0; i < kPaddingFiles; ++i) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(padding, "/", i)));
    }
    return absl::OkStatus();
  }

  // A directory for each operation.
  absl::Status MakeTree() const {
    for (std::string_view directory :
         {"/lookup", "/readdir", "/create", "/mkdir", "/unlink", "/rename",
          "/chmod", "/setxattr", "/link", "/symlink", "/data"}) {
      RETURN_IF_ERROR(Mkdir(Backing(directory)));
    }
    RETURN_IF_ERROR(WriteFile(Backing("/lookup/known"), "known\n"));
    RETURN_IF_ERROR(WriteFile(Backing("/readdir/a"), "aa\n"));
    RETURN_IF_ERROR(WriteFile(Backing("/readdir/b"), "bb\n"));
    RETURN_IF_ERROR(WriteFile(Backing("/create/other"), "x\n"));
    RETURN_IF_ERROR(WriteFile(Backing("/mkdir/other2"), "x\n"));
    RETURN_IF_ERROR(WriteFile(Backing("/unlink/victim"), "victim\n"));
    RETURN_IF_ERROR(WriteFile(Backing("/rename/from"), "from\n"));
    RETURN_IF_ERROR(WriteFile(Backing("/chmod/file"), "plain\n"));
    RETURN_IF_ERROR(syscalls::chmod(Backing("/chmod/file"), kOldMode));
    RETURN_IF_ERROR(WriteFile(Backing("/setxattr/named"), "plain\n"));
    RETURN_IF_ERROR(WriteFile(Backing("/symlink/other3"), "x\n"));
    RETURN_IF_ERROR(
        WriteFile(Backing("/data/written"), std::string(kPageSize, 'z')));
    for (int i = 0; i < kFilesBeforeTheTarget; ++i) {
      RETURN_IF_ERROR(WriteFile(Backing(absl::StrCat("/link/fill", i))));
    }
    return WriteFile(Backing("/link/target"), "target\n");
  }

  void StartCounted() {
    ASSERT_THAT(Start(), IsOk());
    ASSERT_OK_AND_ASSIGN(daemon_.pid, mount_->Running());
  }

  // dcfs lists the directories of the changes and looks up what they change. It
  // is not asked for what the lookup, the listing and the stat are to find.
  static void LearnTheTree() {
    for (std::string_view directory :
         {"/create", "/mkdir", "/unlink", "/rename", "/chmod", "/setxattr",
          "/link", "/symlink", "/data"}) {
      ASSERT_THAT(ListDirectory(Served(directory)), IsOk());
    }
    for (std::string_view name :
         {"/lookup", "/readdir", "/unlink/victim", "/rename/from",
          "/chmod/file", "/setxattr/named", "/link/target", "/data/written"}) {
      ASSERT_EQ(Lookup(Served(name)), "ok") << name;
    }
  }

  // Drops the kernel's caches, with no sync, which would meet the failed disk.
  // Then it waits until the kernel holds `held` objects of dcfs but the root.
  absl::Status ForgetAllBut(int held) const {
    RETURN_IF_ERROR(DropKernelCaches());
    return RunCommand({"/test/data/testutil", "waitcount", daemon_.counters,
                       absl::StrCat("lookup_nodes-", held, "==root_lookups-0"),
                       "--", absl::StrCat(daemon_.pid)});
  }

  // Appends a page to the file and keeps it open: a dirty page of the backing
  // file, which the kernel writes with no request to dcfs.
  absl::Status OpenWriter() {
    ASSIGN_OR_RETURN(writer_, BackingOpenat(DirFd::kCwd, Served(kWritten),
                                            O_WRONLY | O_APPEND));
    std::string page(kPageSize, 'w');
    return BackingWrite(*writer_, page.data(), page.size()).status();
  }

  // Closes all that the test holds open.
  void Release() {
    for (std::optional<FileDescriptor> *absl_nonnull held :
         {&writer_, &link_directory_}) {
      if (held->has_value()) LogIfFailed((*held)->Close(), "a held file");
      held->reset();
    }
    pinned_.clear();
  }

  // Keeps every inode of the tree in btrfs's memory, so that the failure meets
  // metadata and never the read of an inode: that one makes a kernel WARNING,
  // which fails a guest (test/qemu/README.md, "Fault injection").
  absl::Status PinInodes() {
    ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(Backing("")));
    paths.push_back(Backing(""));
    for (const std::string &path : paths) {
      ASSIGN_OR_RETURN(FileDescriptor pin,
                       BackingOpenat(DirFd::kCwd, path, O_PATH | O_NOFOLLOW));
      pinned_.push_back(std::move(pin));
    }
    return absl::OkStatus();
  }

  // Writes back all but the writer's inode: an fsync must have to read. A
  // freeze does it, as a sync leaves xfs's metadata in its log alone
  // (fs/xfs/xfs_super.c:xfs_fs_sync_fs, xfs_fs_freeze, Linux v6.18). On xfs a
  // change of the file's inode then keeps the inode's block in memory: without
  // it the append reads that block for the new time, and that failure shuts xfs
  // down before a write-back can fail. xfs's own push of its log would let go
  // of the block, so it comes in two hours; the thaw starts it anew
  // (fs/xfs/xfs_super.c:xfs_fs_unfreeze).
  absl::Status CleanTheBacking() const {
    if (fstype_ == "xfs") {
      RETURN_IF_ERROR(
          Write("/proc/sys/fs/xfs/xfssyncd_centisecs", 0, "720000"));
    }
    ASSIGN_OR_RETURN(FrozenFilesystem frozen,
                     FrozenFilesystem::Freeze(std::string(kFaultySource)));
    RETURN_IF_ERROR(frozen.Thaw());
    if (fstype_ != "xfs") return absl::OkStatus();
    return syscalls::chmod(Served(kWritten), kOldMode);
  }

  // Everything that comes before the failure.
  void Prepare() {
    if (GetParam() == Failure::kReadsAfterAnFsync) {
      std::string block = absl::StrCat(kFaultySource, "/block-", name_);
      ASSERT_THAT(WriteFile(block, std::string(kPageSize, 'b')), IsOk());
      ASSERT_EQ(FsyncOutcome(block), "ok");
    }
    ASSERT_THAT(OpenWriter(), IsOk());
    if (GetParam() == Failure::kReads) {
      ASSERT_THAT(CleanTheBacking(), IsOk());
    }
    if (fstype_ == "btrfs" && pins_inodes_) ASSERT_THAT(PinInodes(), IsOk());
    // The written file and its directory.
    ASSERT_THAT(ForgetAllBut(2), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string counters,
                         ReadFileToString(daemon_.counters));
    ASSERT_THAT(WriteFile(kCountersBefore, counters), IsOk());
  }

  // The disk fails from now on. A filesystem finds out that its writes fail
  // when its journal commits, so there reads work until it has.
  void Inject() {
    if (FailsReadsAlone(GetParam())) {
      ASSERT_THAT(backing_disk_->ErrorReads(), IsOk());
    } else {
      ASSERT_THAT(backing_disk_->ErrorWrites(), IsOk());
      CommitAJournal(kFaultySource);
      ASSERT_THAT(Outcome(WriteFile(Backing("/refused"))), IsAnError());
    }
    if (GetParam() == Failure::kReadsAndWrites) {
      ASSERT_THAT(backing_disk_->ErrorReadsAndWrites(), IsOk());
    }
    if (GetParam() == Failure::kDeadDisk) {
      ASSERT_THAT(backing_disk_->Kill(), IsOk());
    }
    ASSERT_THAT(DropKernelCaches(), IsOk());
  }

  // The sectors that have been read from the backing disk.
  absl::StatusOr<uint64_t> SectorsRead() const {
    ASSIGN_OR_RETURN(struct stat disk, syscalls::stat(backing_disk_->Path()));
    ASSIGN_OR_RETURN(std::string text,
                     ReadFileToString(absl::StrFormat(
                         "/sys/dev/block/%d:%d/stat", major(disk.st_rdev),
                         minor(disk.st_rdev))));
    std::vector<std::string_view> fields =
        absl::StrSplit(text, ' ', absl::SkipWhitespace());
    constexpr size_t kSectors = 2;
    uint64_t sectors = 0;
    if (fields.size() <= kSectors ||
        !absl::SimpleAtoi(fields[kSectors], &sectors)) {
      return InternalErrorBuilder() << "no count of sectors: " << text;
    }
    return sectors;
  }

  // What dcfs answers from the backing filesystem, `outcome`, is the `truth` or
  // an error. The truth counts only if the disk was asked, or no failure was
  // met, or `in_memory`: what is asked for may be in btrfs's memory
  // (PinInodes). Returns whether it was an error.
  bool ExpectTruthOrError(std::string_view truth,
                          absl::FunctionRef<std::string()> fill,
                          bool in_memory = false) const {
    absl::StatusOr<uint64_t> before = SectorsRead();
    std::string outcome = fill();
    absl::StatusOr<uint64_t> after = SectorsRead();
    EXPECT_THAT(before, IsOk());
    EXPECT_THAT(after, IsOk());
    LOG(INFO) << "for " << truth << ": " << outcome;
    if (outcome != truth) {
      EXPECT_THAT(outcome, IsAnError());
      return true;
    }
    if (!in_memory) {
      EXPECT_NE(before, after)
          << truth << " came from memory: no failure was met";
    }
    return false;
  }

  void ExpectFillsFail() {
    // dcfs reads the one name alone. fault_recover_btrfs_unpinned_test has it
    // fail.
    bool lookup = ExpectTruthOrError(
        "6", [] { return SizeOf(Served("/lookup/known")); },
        /*in_memory=*/fstype_ == "btrfs" && pins_inodes_);
    readdir_failed_ =
        ExpectTruthOrError("a b", [] { return Names(Served("/readdir")); });
    if (GetParam() != Failure::kWrites) {
      EXPECT_TRUE(lookup || readdir_failed_) << "no failing read was met";
    }
  }

  void ExpectChangesFail() {
    EXPECT_THAT(Outcome(WriteFile(Served("/create/new"))), IsAnError());
    EXPECT_THAT(Outcome(Mkdir(Served("/mkdir/newdir"))), IsAnError());
    EXPECT_THAT(Outcome(syscalls::unlink(Served("/unlink/victim"))),
                IsAnError());
    EXPECT_THAT(
        Outcome(syscalls::rename(Served("/rename/from"), Served("/rename/to"))),
        IsAnError());
    ExpectAttributeChangesFailOrAreKept();
    EXPECT_THAT(Outcome(HardLink(Served("/link/target"), Served("/link/hard"))),
                IsAnError());
    ExpectTheLinksTargetIsNotGone();
    EXPECT_THAT(Outcome(syscalls::symlink("other3", Served("/symlink/sym"))),
                IsAnError());
  }

  // The kernel holds the inodes (dcfs has a descriptor), so these need no read,
  // and a filesystem that has not given up may take them into its journal.
  void ExpectAttributeChangesFailOrAreKept() {
    std::string chmod =
        Outcome(syscalls::chmod(Served("/chmod/file"), kNewMode));
    LOG(INFO) << "chmod: " << chmod;
    chmod_done_ =
        chmod == "ok" && fstype_ != "xfs" && FailsReadsAlone(GetParam());
    if (!chmod_done_) EXPECT_THAT(chmod, IsAnError());
    EXPECT_THAT(ModeOf(Served("/chmod/file")),
                AnyOf(chmod_done_ ? "600" : "644", IsAnError()));

    std::string setxattr = Outcome(SetUserXattr(Served("/setxattr/named")));
    LOG(INFO) << "setxattr: " << setxattr;
    setxattr_done_ =
        setxattr == "ok" && fstype_ == "ext4" && FailsReadsAlone(GetParam());
    if (!setxattr_done_) EXPECT_THAT(setxattr, IsAnError());
  }

  // The failed link left the attributes of its target unknown, unless they
  // could be read again. A stat of the target then answers as the backing
  // filesystem would: the size if that still has the inode, else EIO. With the
  // directory held, the stat sends the lookup of the target alone. To open the
  // directory may itself take the read that fails.
  void ExpectTheLinksTargetIsNotGone() {
    absl::StatusOr<FileDescriptor> directory =
        BackingOpenat(DirFd::kCwd, Served("/link"), O_PATH | O_DIRECTORY);
    if (!directory.ok()) {
      EXPECT_EQ(Outcome(directory.status()), "EIO");
      EXPECT_THAT(ForgetAllBut(2), IsOk());
      return;
    }
    link_directory_ = *std::move(directory);
    EXPECT_THAT(ForgetAllBut(3), IsOk());
    std::string size = SizeOf(Served("/link/target"));
    LOG(INFO) << "the link's target: " << size;
    EXPECT_THAT(size, AnyOf("7", "EIO"));
  }

  // The writer's page is dirty. Where only reads fail, a page is made now, and
  // its write-back must read the metadata that places it.
  void ExpectDataFails() {
    if (GetParam() == Failure::kReads) {
      LOG(INFO) << "append: "
                << Outcome(Write(Served(kWritten), O_APPEND, "y\n"));
    }
    std::string fsync = FsyncOutcome(Served(kWritten));
    LOG(INFO) << "fsync: " << fsync;
    if (GetParam() == Failure::kReadsAfterAnFsync) {
      EXPECT_EQ(fsync, "ok");
    } else {
      EXPECT_THAT(fsync, IsAnError());
      fsync_failed_ = true;
    }
    if (fstype_ == "xfs" && GetParam() == Failure::kReads) {
      EXPECT_THAT(KernelLog(), IsOkAndHolds(Not(HasSubstr("Shutting down"))));
    }
    // A byte in the file's first page, which is not in memory.
    EXPECT_THAT(Outcome(Write(Served(kWritten), 0, "\n")), IsAnError());
  }

  // Counts the ways in which the cache says that `name` is not there: by its
  // row, or by none in a directory whose names are all known.
  std::string AbsentName(std::string_view directory,
                         std::string_view name) const {
    return absl::StrCat(
        "SELECT (SELECT count(*) FROM dentries WHERE state = 'absent' AND "
        "name = ",
        Quoted(name),
        ") + (SELECT count(*) FROM directories WHERE children_complete = 1 AND "
        "inode IN ",
        IdOf(directory),
        " AND NOT EXISTS (SELECT 1 FROM dentries WHERE name = ", Quoted(name),
        "))");
  }

  // The row's id of the object that the backing filesystem had at `path` before
  // the failure.
  std::string IdOf(std::string_view path) const {
    return absl::StrCat(
        "(SELECT id FROM inodes WHERE backing_ino = ", inodes_.at(path), ")");
  }

  // Counts the row of the object at `path` if its attributes are known and
  // `are`.
  std::string KnownAttributes(std::string_view path,
                              std::string_view are) const {
    return absl::StrCat("SELECT count(*) FROM inodes WHERE backing_ino = ",
                        inodes_.at(path), " AND attrs_valid = 1 AND ", are);
  }

  void ExpectNone(const std::string &count) const {
    EXPECT_THAT(Count(count), IsOkAndHolds(0)) << count;
  }

  // The cache says of nothing that failed that it was done, and of nothing that
  // is there that it is gone.
  void ExpectNothingWrongRecorded() const {
    // The daemon has then done the work that follows the closes.
    ASSERT_THAT(RunCommand({"/test/data/testutil", "waithandles",
                            daemon_.counters, std::string(kCountersBefore),
                            "--", absl::StrCat(daemon_.pid)}),
                IsOk());
    ASSERT_THAT(mount_->Alive(), IsOk());
    ExpectNone(AbsentName("/lookup", "known"));
    ExpectNone(AbsentName("/readdir", "a"));
    ExpectNone(AbsentName("/readdir", "b"));
    ExpectNone(AbsentName("/unlink", "victim"));
    ExpectNone(AbsentName("/rename", "from"));
    ExpectNone(AbsentName("/chmod", "file"));
    ExpectNone(AbsentName("/setxattr", "named"));
    ExpectNone(AbsentName("/link", "target"));
    ExpectNone(AbsentName("/data", "written"));
    for (std::string_view name : kNewNames) ExpectNone(PresentName(name));
    if (readdir_failed_) {
      ExpectNone(absl::StrCat(
          "SELECT count(*) FROM directories WHERE children_complete = 1 AND "
          "inode IN ",
          IdOf("/readdir")));
    }
    ExpectAttributesRecordedRight();
  }

  void ExpectAttributesRecordedRight() const {
    std::string is_new = absl::StrCat("(mode & 4095) = ", kNewMode);
    if (chmod_done_) {
      ExpectNone(KnownAttributes("/chmod/file", absl::StrCat("NOT ", is_new)));
    } else if (ModeOf(Backing("/chmod/file")) != "600") {
      // btrfs changes the inode in memory before its transaction fails, and
      // what it then has is right to record.
      ExpectNone(KnownAttributes("/chmod/file", is_new));
    }
    ExpectNone(absl::StrCat("SELECT count(*) FROM xattrs WHERE state = '",
                            setxattr_done_ ? "absent" : "present",
                            "' AND name = ", Quoted("user.k"), " AND inode IN ",
                            IdOf("/setxattr/named")));
    ExpectNone(KnownAttributes("/link/target", "nlink = 2"));
    ExpectNone(KnownAttributes(kWritten, "true"));
  }

  // The disk works again. A backing filesystem that has given up is mounted
  // again, with a new run of dcfs, which recovers the dirty rows.
  void Recover() {
    Release();
    ASSERT_THAT(backing_disk_->Heal(), IsOk());
    absl::Status works = WorksWithNoRemount();
    LOG(INFO) << "the backing filesystem, with no remount: " << works;
    in_place_ = works.ok();
    if (GetParam() == Failure::kReadsAfterAnFsync) EXPECT_TRUE(in_place_);
    if (!in_place_) {
      ASSERT_NO_FATAL_FAILURE(Remount());
      return;
    }
    if (!fsync_failed_) return;
    // The write-back lost the file's pages. No sync point may clear its row,
    // so that a restart reads the file's attributes again.
    EXPECT_THAT(Count(absl::StrCat("SELECT count(*) FROM dirty WHERE inode IN ",
                                   IdOf(kWritten))),
                IsOkAndHolds(Ge(1)));
  }

  // A change of the backing filesystem, and its commit.
  absl::Status WorksWithNoRemount() const {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(kFaultySource, "/probe-", name_)));
    ASSIGN_OR_RETURN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, kFaultySource, O_RDONLY | O_DIRECTORY));
    return BackingSyncfs(root);
  }

  void Remount() {
    in_place_ = false;
    ASSERT_THAT(mount_->Crash(), IsOk());
    ASSERT_THAT(HealAndStart(), IsOk());
    ASSERT_OK_AND_ASSIGN(daemon_.pid, mount_->Running());
  }

  void ExpectOperationsWork() {
    ASSERT_THAT(mount_->Alive(), IsOk());
    ASSERT_THAT(ForgetAllBut(0), IsOk());
    EXPECT_EQ(SizeOf(Served("/lookup/known")), "6");
    EXPECT_EQ(Names(Served("/readdir")), "a b");
    EXPECT_THAT(WriteFile(Served("/create/new")), IsOk());
    EXPECT_THAT(Mkdir(Served("/mkdir/newdir")), IsOk());
    EXPECT_THAT(syscalls::unlink(Served("/unlink/victim")), IsOk());
    EXPECT_THAT(syscalls::rename(Served("/rename/from"), Served("/rename/to")),
                IsOk());
    // A chmod that was done may be lost with the journal.
    EXPECT_EQ(ModeOf(Served("/chmod/file")), ModeOf(Backing("/chmod/file")));
    EXPECT_THAT(syscalls::chmod(Served("/chmod/file"), kNewMode), IsOk());
    EXPECT_EQ(ModeOf(Served("/chmod/file")), "600");
    EXPECT_THAT(SetUserXattr(Served("/setxattr/named")), IsOk());
    EXPECT_THAT(HardLink(Served("/link/target"), Served("/link/hard")), IsOk());
    EXPECT_THAT(syscalls::symlink("other3", Served("/symlink/sym")), IsOk());
  }

  std::string AppendAndSync() {
    absl::Status opened = OpenWriter();
    std::string outcome =
        opened.ok() ? FsyncOutcome(Served(kWritten)) : Outcome(opened);
    Release();
    return outcome;
  }

  // ext4 takes a group of blocks whose bitmap it could not read for corrupt,
  // and allocates nothing in it (EUCLEAN) until it is mounted again.
  void ExpectDataIsWritten() {
    std::string written = AppendAndSync();
    if (written == "EUCLEAN" && GetParam() != Failure::kReadsAfterAnFsync) {
      LOG(INFO) << "ext4 allocates nothing before a remount";
      ASSERT_NO_FATAL_FAILURE(Remount());
      ASSERT_THAT(ForgetAllBut(0), IsOk());
      written = AppendAndSync();
    }
    EXPECT_EQ(written, "ok");
  }

  void ExpectBackingHasTheChanges() const {
    EXPECT_EQ(Names(Backing("/create")), "new other");
    EXPECT_EQ(Names(Backing("/mkdir")), "newdir other2");
    EXPECT_EQ(Names(Backing("/unlink")), "");
    EXPECT_EQ(Names(Backing("/rename")), "to");
    EXPECT_EQ(ModeOf(Backing("/chmod/file")), "600");
    EXPECT_THAT(UserXattr(Backing("/setxattr/named")), IsOkAndHolds("v"));
    ASSERT_OK_AND_ASSIGN(struct stat target,
                         syscalls::stat(Backing("/link/target")));
    EXPECT_EQ(target.st_nlink, 2);
    EXPECT_THAT(syscalls::readlink(Backing("/symlink/sym")),
                IsOkAndHolds("other3"));
  }

  // The pages of a write-back that failed are lost, and the size of the file
  // goes back when the filesystem lets go of its inode. dcfs serves the size it
  // read until a restart (test/qemu/README.md, "Not covered"), so there the
  // written file is left out.
  void ExpectServed() const {
    if (!in_place_ || !fsync_failed_) {
      ExpectServedWithTimes();
    } else {
      ExpectServedWithTimes(/*except=*/kWritten);
    }
    std::string unknown =
        "SELECT count(*) FROM dentries WHERE state = "
        "'unknown' AND name = ";
    for (std::string_view name : kNewNames) {
      ExpectNone(absl::StrCat(unknown, Quoted(name)));
    }
    EXPECT_THAT(mount_->Alive(), IsOk());
  }

  // The names that the operations make.
  static constexpr std::array<std::string_view, 5> kNewNames = {
      "new", "newdir", "to", "hard", "sym"};
  static constexpr std::string_view kWritten = "/data/written";
  static constexpr std::string_view kCountersBefore = "/tmp/counters.before";

  DaemonCounters daemon_ = {.counters = "/tmp/counters",
                            .mount = std::string(kFaultyMount)};
  std::optional<FileDescriptor> writer_;
  std::optional<FileDescriptor> link_directory_;
  bool pins_inodes_ = DCFS_PIN_INODES;
  std::vector<FileDescriptor> pinned_;
  absl::flat_hash_map<std::string, ino_t> inodes_;
  bool in_place_ = false;
  bool readdir_failed_ = false;
  bool chmod_done_ = false;
  bool setxattr_done_ = false;
  bool fsync_failed_ = false;
};

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Failures, FaultRecoverTest,
                         ::testing::ValuesIn(FailuresOf(kFstype)),
                         [](const ::testing::TestParamInfo<Failure> &failure) {
                           return std::string(FailureName(failure.param));
                         });

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FaultRecoverTest, OperationsFailThenWork) {
  ASSERT_NO_FATAL_FAILURE(Prepare());
  ASSERT_NO_FATAL_FAILURE(Inject());
  ExpectFillsFail();
  ExpectChangesFail();
  ExpectDataFails();
  ASSERT_NO_FATAL_FAILURE(ExpectNothingWrongRecorded());

  ASSERT_NO_FATAL_FAILURE(Recover());
  ASSERT_NO_FATAL_FAILURE(ExpectOperationsWork());
  ASSERT_NO_FATAL_FAILURE(ExpectDataIsWritten());
  ExpectBackingHasTheChanges();
  ExpectServed();
}

}  // namespace
}  // namespace dcfs
