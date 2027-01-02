// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a start does with a log of the cache that is in the kernel's memory and
// not on the disk, as a sync that failed leaves it (formal/README.md, "A sync
// that fails").
#include <fcntl.h>

#include <cerrno>
#include <memory>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/faulty_disks_test.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

class CacheLogRewriteTest : public FaultyDisksTest {
 protected:
  CacheLogRewriteTest() : FaultyDisksTest("ext4") {}

  std::string CacheDb() const {
    return absl::StrCat(kFaultyCache, "/", name_, ".db");
  }

  // Leaves `bytes` in the memory of the log, clean, and zeros on its disk, as a
  // write that fails does.
  void LoseTheLog(const std::string &bytes) const {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor log,
        BackingOpenat(DirFd::kCwd, absl::StrCat(CacheDb(), "-wal"), O_RDWR));
    std::string zeros(bytes.size(), '\0');
    ASSERT_THAT(BackingPwrite(log, zeros.data(), zeros.size(), 0), IsOk());
    ASSERT_THAT(BackingFsync(log), IsOk());
    ASSERT_THAT(cache_disk_->ErrorWrites(), IsOk());
    ASSERT_THAT(BackingPwrite(log, bytes.data(), bytes.size(), 0), IsOk());
    ASSERT_EQ(StatusToErrno(BackingFsync(log)), EIO);
    ASSERT_THAT(cache_disk_->Heal(), IsOk());
  }
};

// The next start on the same boot, with no record of the failure: dcfs was
// killed before it made one. It puts what it reads of the log on the disk, or
// is refused and may be tried again.
// No proof: it is which pages the kernel has written. What is lost
// otherwise is shown of a model
// (//formal:known_bug_cachefs_wal_log_not_rewritten_test).
TEST_F(CacheLogRewriteTest, AStartPutsTheLogThatItReadsOnTheDisk) {
  std::string path = absl::StrCat(CacheDb(), "-wal");
  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(WriteFile(Served("/made")), IsOk());
  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string bytes, ReadFileToString(path));
  ASSERT_FALSE(bytes.empty());
  ASSERT_NO_FATAL_FAILURE(LoseTheLog(bytes));

  ASSERT_THAT(cache_disk_->ErrorWrites(), IsOk());
  EXPECT_THAT(Start().ToString(), HasSubstr("may be tried again"));
  ASSERT_THAT(cache_disk_->Heal(), IsOk());
  // This one is refused once it has the cache open, and leaves the log.
  absl::StatusOr<std::unique_ptr<DaemonMount>> refused =
      StartDcfsMount({.source = Backing(""),
                      .mountpoint = std::string(kFaultyMount),
                      .cache_db = CacheDb(),
                      .flags = {"mountpoints=not_there"}});
  EXPECT_THAT(refused.status().ToString(),
              HasSubstr("must name a directory in SOURCE's root"));

  // What the disk has.
  ASSERT_THAT(UnmountDisks(), IsOk());
  ASSERT_THAT(MountDisks(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string durable, ReadFileToString(path));
  // Not EXPECT_EQ: a failure would print the files.
  EXPECT_TRUE(durable == bytes) << "the disk lacks the log that a start read";
  ASSERT_THAT(Start(), IsOk());
  EXPECT_EQ(Lookup(Served("/made")), "ok");
  ExpectServedAsBacking();
}

}  // namespace
}  // namespace dcfs
