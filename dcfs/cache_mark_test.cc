// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CacheMark (dcfs/cache_mark.h): when the mark is there, and that each change
// of it is followed by an fsync of its directory, which a link-time wrap of
// fsync counts and fails. What that fsync makes durable is the kernel's
// (kernel_facts_full_disk_unlink_test).
#include "dcfs/cache_mark.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <memory>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// The fsyncs since the test began, and whether each fails (with EBADF).
struct Fsyncs {
  int calls = 0;
  bool fail = false;
};
constinit Fsyncs fsyncs;

}  // namespace
}  // namespace dcfs

extern "C" int __real_fsync(int fd);
// The prototype of the function the linker's --wrap calls instead.
extern "C" decltype(__real_fsync) __wrap_fsync;

extern "C" int __wrap_fsync(int fd) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "fsync"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  ++dcfs::fsyncs.calls;
  return __real_fsync(dcfs::fsyncs.fail ? -1 : fd);
}

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

class CacheMarkTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(path_, syscalls::mkdtemp("/tmp/cache_mark_XXXXXX"));
    ASSERT_NO_FATAL_FAILURE(NewRun());
    fsyncs = {};
  }
  void TearDown() override {
    fsyncs = {};
    if (run_ != nullptr) EXPECT_THAT(run_->Remove(), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, path_, AT_REMOVEDIR), IsOk());
  }

  // Another run of the daemon over the same database.
  void NewRun() {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor dir,
        BackingOpenat(DirFd::kCwd, path_, O_RDONLY | O_DIRECTORY));
    run_ = std::make_unique<CacheMark>(std::move(dir), "db");
  }

  std::string path_;
  absl_nullable std::unique_ptr<CacheMark> run_;
};

TEST_F(CacheMarkTest, ItIsAFileBesideTheDatabaseOnceMadeUntilRemoved) {
  EXPECT_THAT(run_->IsThere(), IsOkAndHolds(false));
  ASSERT_THAT(run_->Make(), IsOk());
  EXPECT_EQ(fsyncs.calls, 1);
  EXPECT_THAT(run_->IsThere(), IsOkAndHolds(true));
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, absl::StrCat(path_, "/db-recorded")),
              IsOk());
  EXPECT_FALSE(run_->IsGone());
  // One that is there is made again.
  ASSERT_THAT(run_->Make(), IsOk());

  fsyncs = {};
  ASSERT_THAT(run_->Remove(), IsOk());
  EXPECT_EQ(fsyncs.calls, 1);
  EXPECT_THAT(run_->IsThere(), IsOkAndHolds(false));
  EXPECT_TRUE(run_->IsGone());
}

// Each open on a full disk asks for the removal.
TEST_F(CacheMarkTest, OneThatIsKnownToBeGoneCostsNoSync) {
  ASSERT_THAT(run_->Remove(), IsOk());
  // The first time it does: an earlier run may have removed it without.
  EXPECT_EQ(fsyncs.calls, 1);
  ASSERT_THAT(run_->Remove(), IsOk());
  EXPECT_EQ(fsyncs.calls, 1);

  ASSERT_NO_FATAL_FAILURE(NewRun());
  EXPECT_FALSE(run_->IsGone());
  ASSERT_THAT(run_->Remove(), IsOk());
  EXPECT_EQ(fsyncs.calls, 2);
}

TEST_F(CacheMarkTest, ARemovalThatIsNotDurableIsNone) {
  ASSERT_THAT(run_->Make(), IsOk());
  fsyncs = {.fail = true};
  EXPECT_EQ(StatusToErrno(run_->Remove()), EBADF);
  EXPECT_FALSE(run_->IsGone());
  fsyncs = {};
  ASSERT_THAT(run_->Remove(), IsOk());
  EXPECT_EQ(fsyncs.calls, 1);
  EXPECT_TRUE(run_->IsGone());
}

TEST_F(CacheMarkTest, OneMadeButNotDurablyIsRemovedDurablyAgain) {
  ASSERT_THAT(run_->Remove(), IsOk());
  fsyncs = {.fail = true};
  EXPECT_EQ(StatusToErrno(run_->Make()), EBADF);
  EXPECT_FALSE(run_->IsGone());
  fsyncs = {};
  ASSERT_THAT(run_->Remove(), IsOk());
  EXPECT_EQ(fsyncs.calls, 1);
  EXPECT_THAT(run_->IsThere(), IsOkAndHolds(false));
}

// A directory in its place: neither call can do its work.
TEST_F(CacheMarkTest, WhatCannotBeMadeOrRemovedIsAnError) {
  constexpr mode_t kDirectoryMode = 0700;
  std::string mark = absl::StrCat(path_, "/db", CacheMark::kSuffix);
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, mark, kDirectoryMode), IsOk());
  EXPECT_EQ(StatusToErrno(run_->Make()), EISDIR);
  EXPECT_EQ(StatusToErrno(run_->Remove()), EISDIR);
  EXPECT_FALSE(run_->IsGone());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, mark, AT_REMOVEDIR), IsOk());
}

}  // namespace
}  // namespace dcfs
