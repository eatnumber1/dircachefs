// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The durable dirty set, and the recovery from it. After a power cut the cache
// database can be ahead of the backing filesystem: it has the state after a
// mutation that the backing lost. A power cut ends a guest, so this makes what
// one leaves: mutations through dcfs, a SIGKILL of the daemon, each mutation
// undone on the backing, and a start on the same database. dcfs then serves
// the backing's state of all that was touched, and the rest from the cache,
// with no read of the disk. A clean stop is known as one. One test: its run is
// traced too (trace_power_test).
#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ContainsRegex;
using ::testing::ElementsAre;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kUnclean = "did not shut down cleanly";
// chosen: the mode a file starts with, and another.
constexpr mode_t kMode = 0644;
constexpr mode_t kNewMode = 0600;

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

absl::StatusOr<mode_t> ModeOf(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
  return st.st_mode & kModeBits;
}

absl::Status Chmod(const std::string &path, mode_t mode) {
  return BackingFchmodat(DirFd::kCwd, path, mode, 0);
}

class PowerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    for (std::string_view directory : {"a", "b", "c", "empty"}) {
      ASSERT_THAT(Mkdir(Src(directory)), IsOk());
    }
    for (std::string_view file : {"a/a1", "b/b1", "c/c1", "c/c2", "f", "g"}) {
      ASSERT_THAT(WriteFile(Src(file), file), IsOk());
    }
    ASSERT_THAT(WriteFile(page_, std::string(kPage, 'x')), IsOk());
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  absl::Status Start() {
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = source_,
                                             .mountpoint = std::string(kMnt),
                                             .cache_db = "/cache/dcfs.db"}));
    ASSIGN_OR_RETURN(daemon_.pid, mount_->Running());
    return absl::OkStatus();
  }

  std::string Src(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
  }

  // c and g, which no lost mutation touched, need no read of the disk.
  void ExpectUntouchedServedFromTheCache() const {
    ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
    ASSERT_THAT(WaitForForgets(daemon_), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    EXPECT_THAT(ListDirectory(Mnt("c")), IsOkAndHolds(ElementsAre("c1", "c2")));
    for (std::string_view file : {"c/c1", "c/c2", "g"}) {
      ASSERT_OK_AND_ASSIGN(struct stat served, syscalls::stat(Mnt(file)));
      EXPECT_EQ(served.st_size, file.size()) << file;
    }
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
    // The counter sees a read.
    EXPECT_THAT(ReadFileToString(page_), IsOk());
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(Gt(before)));
  }

  // Each kind of mutation: a create, an unlink, a rename and a chmod.
  static absl::Status Mutate() {
    RETURN_IF_ERROR(WriteFile(Mnt("a/new")));
    RETURN_IF_ERROR(syscalls::unlink(Mnt("a/a1")));
    RETURN_IF_ERROR(syscalls::rename(Mnt("b/b1"), Mnt("b/b2")));
    return Chmod(Mnt("f"), kNewMode);
  }

  // The backing filesystem as it was before Mutate().
  absl::Status LoseTheMutations() const {
    RETURN_IF_ERROR(syscalls::unlink(Src("a/new")));
    RETURN_IF_ERROR(WriteFile(Src("a/a1"), "a/a1"));
    RETURN_IF_ERROR(syscalls::rename(Src("b/b2"), Src("b/b1")));
    return Chmod(Src("f"), kMode);
  }

  static constexpr size_t kPage = 4096;

  std::string source_ = absl::StrCat(TestTmp(), "/src");
  // On the same disk, unknown to dcfs. A page is not kept in the inode.
  std::string page_ = absl::StrCat(TestTmp(), "/page");
  DaemonCounters daemon_ = {.counters = "/tmp/counters",
                            .mount = std::string(kMnt)};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

TEST_F(PowerTest, WhatTheBackingLostIsForgottenAndTheRestIsServed) {
  // No sync point of dcfs's own empties the dirty set, in a noisy guest too.
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());

  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(Snapshot(kMnt), IsOk());
  EXPECT_THAT(mount_->Log(), IsOkAndHolds(Not(HasSubstr(kUnclean))));
  ASSERT_THAT(mount_->Unmount(), IsOk());

  ASSERT_THAT(Start(), IsOk());
  EXPECT_THAT(mount_->Log(), IsOkAndHolds(Not(HasSubstr(kUnclean))));
  ASSERT_NO_FATAL_FAILURE(ExpectUntouchedServedFromTheCache());

  ASSERT_THAT(Mutate(), IsOk());
  EXPECT_THAT(ListDirectory(Mnt("a")), IsOkAndHolds(ElementsAre("new")));
  EXPECT_THAT(ListDirectory(Mnt("b")), IsOkAndHolds(ElementsAre("b2")));
  EXPECT_THAT(ModeOf(Mnt("f")), IsOkAndHolds(kNewMode));
  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_THAT(LoseTheMutations(), IsOk());

  ASSERT_THAT(Start(), IsOk());
  // First, before anything reads a directory of the backing again.
  ASSERT_NO_FATAL_FAILURE(ExpectUntouchedServedFromTheCache());
  EXPECT_THAT(mount_->Log(), IsOkAndHolds(ContainsRegex(absl::StrCat(
                                 kUnclean, ".*recovered [1-9][0-9]* dirty"))));
  EXPECT_THAT(syscalls::stat(Mnt("a/new")),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ReadFileToString(Mnt("a/a1")), IsOkAndHolds("a/a1"));
  EXPECT_THAT(syscalls::stat(Mnt("b/b2")),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(syscalls::stat(Mnt("b/b1")), IsOk());
  EXPECT_THAT(ModeOf(Mnt("f")), IsOkAndHolds(kMode));
  EXPECT_THAT(ListDirectory(Mnt("a")), IsOkAndHolds(ElementsAre("a1")));
}

}  // namespace
}  // namespace dcfs
