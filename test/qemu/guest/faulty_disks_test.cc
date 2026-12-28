// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/faulty_disks_test.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/sqlite.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// xfs has no such options. ext4 is told what to do on an error, which its
// superblock says otherwise.
std::string MountOptions(std::string_view fstype, std::string_view on_error) {
  if (fstype == "ext4") {
    return absl::StrCat("commit=2147483,no_prefetch_block_bitmaps,errors=",
                        on_error);
  }
  if (fstype == "btrfs") return "commit=2147483";
  return "";
}

absl::Status MountDisk(const FaultDisk &disk, std::string_view fstype,
                       std::string_view on_error, std::string_view at) {
  RETURN_IF_ERROR(OkIfErrno(Mkdir(at), EEXIST));
  return BackingMount(disk.Path().c_str(), at, std::string(fstype).c_str(), 0,
                      MountOptions(fstype, on_error).c_str());
}

}  // namespace

std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

std::string Lookup(const std::string &path) {
  return Outcome(syscalls::stat(path).status());
}

std::string Names(const std::string &path) {
  absl::StatusOr<std::vector<std::string>> names = ListDirectory(path);
  if (!names.ok()) return Outcome(names.status());
  return absl::StrJoin(*names, " ");
}

void CommitAJournal(std::string_view directory) {
  absl::Status written = WriteFile(absl::StrCat(directory, "/trigger"));
  absl::StatusOr<FileDescriptor> root =
      BackingOpenat(DirFd::kCwd, directory, O_RDONLY | O_DIRECTORY);
  absl::Status synced = root.ok() ? BackingSyncfs(*root) : root.status();
  LOG(INFO) << directory << ": write " << Outcome(written) << ", syncfs "
            << Outcome(synced);
}

void FaultyDisksTest::SetUp() {
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  writeback_.emplace(std::move(quiet));
  ASSERT_OK_AND_ASSIGN(backing_disk_,
                       FaultDisk::Wrap("fbacking", "/dev/dcfs-scsi/sdc"));
  ASSERT_OK_AND_ASSIGN(cache_disk_,
                       FaultDisk::Wrap("fcache", "/dev/dcfs-scsi/sdd"));
  ASSERT_THAT(MountDisks(), IsOk());
  ASSERT_THAT(OkIfErrno(Mkdir(Backing("")), EEXIST), IsOk());
}

void FaultyDisksTest::TearDown() {
  EXPECT_THAT(NothingReclaimed(), IsOk());
  if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  if (mounted_) EXPECT_THAT(UnmountDisks(), IsOk());
}

absl::Status FaultyDisksTest::MountDisks() {
  RETURN_IF_ERROR(
      MountDisk(*backing_disk_, fstype_, ext4_on_error_, kFaultySource));
  RETURN_IF_ERROR(MountDisk(*cache_disk_, "ext4", "remount-ro", kFaultyCache));
  mounted_ = true;
  return absl::OkStatus();
}

absl::Status FaultyDisksTest::UnmountDisks() {
  mounted_ = false;
  RETURN_IF_ERROR(BackingUmount2(kFaultySource, 0));
  return BackingUmount2(kFaultyCache, 0);
}

absl::Status FaultyDisksTest::Start() {
  ASSIGN_OR_RETURN(
      mount_, StartDcfsMount(
                  {.source = Backing(""),
                   .mountpoint = std::string(kFaultyMount),
                   .cache_db = absl::StrCat(kFaultyCache, "/", name_, ".db")}));
  return absl::OkStatus();
}

absl::Status FaultyDisksTest::HealAndStart() {
  mount_.reset();
  // First, so that a disk that drops writes drops the unmount's too.
  RETURN_IF_ERROR(UnmountDisks());
  RETURN_IF_ERROR(backing_disk_->Heal());
  RETURN_IF_ERROR(cache_disk_->Heal());
  RETURN_IF_ERROR(MountDisks());
  return Start();
}

void FaultyDisksTest::ExpectServedAsBacking() const {
  ASSERT_THAT(DropCaches(kFaultySource), IsOk());
  EXPECT_THAT(CompareTrees(Backing(""), kFaultyMount), IsOk());
}

void FaultyDisksTest::ExpectServedWithTimes(std::string_view except) const {
  ASSERT_THAT(DropCaches(kFaultySource), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> paths, ListTree(Backing("")));
  for (std::string_view path : paths) {
    ASSERT_OK_AND_ASSIGN(struct stat backing, syscalls::stat(path));
    if (!S_ISREG(backing.st_mode) || path == Backing(except)) continue;
    std::string served = Served(absl::StripPrefix(path, Backing("")));
    ASSERT_OK_AND_ASSIGN(struct stat through_dcfs, syscalls::stat(served));
    EXPECT_EQ(through_dcfs.st_atim.tv_sec, backing.st_atim.tv_sec) << served;
    EXPECT_EQ(through_dcfs.st_atim.tv_nsec, backing.st_atim.tv_nsec) << served;
  }
  if (except.empty()) {
    ExpectServedAsBacking();
    return;
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> has, Snapshot(Backing("")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> serves, Snapshot(kFaultyMount));
  auto is_except =
      [line = absl::StrCat(".", except, " ")](std::string_view entry) {
        return entry.starts_with(line);
      };
  EXPECT_EQ(std::erase_if(has, is_except), 1);
  EXPECT_EQ(std::erase_if(serves, is_except), 1);
  EXPECT_EQ(serves, has);
}

absl::Status FaultyDisksTest::SyncPoint() {
  return RunCommand({"/test/data/testutil", "sync-point",
                     std::string(kFaultyMount), "--", "/bin/stat", "-f",
                     std::string(kFaultyMount)});
}

absl::StatusOr<int64_t> FaultyDisksTest::CountInCache(
    std::string_view sql) const {
  std::string cache = absl::StrCat(kFaultyCache, "/", name_, ".db");
  std::string copy = absl::StrCat(TestTmp(), "/copy.db");
  for (std::string_view suffix : {"", "-wal"}) {
    ASSIGN_OR_RETURN(std::string bytes,
                     ReadFileToString(absl::StrCat(cache, suffix)));
    RETURN_IF_ERROR(WriteFile(absl::StrCat(copy, suffix), bytes));
  }
  sqlite3::ConnectionFactory factory = {.path = copy};
  ASSIGN_OR_RETURN(sqlite3::Connection db, factory.Open());
  ASSIGN_OR_RETURN(sqlite3::Statement count,
                   sqlite3::Statement::Prepare(db, sql));
  RETURN_IF_ERROR(count.Step().status());
  return count.Column<int64_t>(0);
}

std::string FaultyDisksTest::Served(std::string_view path) {
  return absl::StrCat(kFaultyMount, path);
}

std::string FaultyDisksTest::Backing(std::string_view path) const {
  return absl::StrCat(kFaultySource, "/", name_, path);
}

}  // namespace dcfs
