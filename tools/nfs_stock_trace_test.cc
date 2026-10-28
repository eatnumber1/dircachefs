// SPDX-License-Identifier: MIT
#include "tools/nfs_stock_trace.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr std::string_view kInstance =
    "/sys/kernel/tracing/instances/dcfs_nfs_stock";

// Like backing_fault_test.cc, these link-time fakes leave ordinary calls real.
// Faults model stat/mkdir permission failures, a busy instance and allocation
// failure while resizing the trace buffer (trace.c's tracing_entries_write).
struct TraceFaults {
  std::optional<int> stat_errno;
  std::optional<int> unlink_errno;
  std::optional<int> mkdir_errno;
  std::optional<int> write_errno;
};

TraceFaults &GetTraceFaults() {
  static absl::NoDestructor<TraceFaults> faults;
  return *faults;
}

}  // namespace
}  // namespace dcfs

// The linker passes libc's NUL-terminated path bytes through this ABI; convert
// them to string_view at entry, as at the syscall exit in syscalls.cc.
extern "C" {
int __real_fstatat64(int dirfd, const void *absl_nonnull path,
                     struct stat64 *absl_nonnull buf, int flags);
int __real_unlinkat(int dirfd, const void *absl_nonnull path, int flags);
int __real_mkdirat(int dirfd, const void *absl_nonnull path, mode_t mode);
ssize_t __real_write(int fd, const void *absl_nonnull buf, size_t count);

int __wrap_fstatat64(int dirfd, const void *absl_nonnull path,
                     struct stat64 *absl_nonnull buf, int flags) {
  std::string_view name(static_cast<const char *>(path));
  auto &fault = dcfs::GetTraceFaults().stat_errno;
  if (name == "/sys/kernel/tracing/instances" && fault.has_value()) {
    errno = *fault;
    fault.reset();
    return -1;
  }
  return __real_fstatat64(dirfd, path, buf, flags);
}

int __wrap_unlinkat(int dirfd, const void *absl_nonnull path, int flags) {
  std::string_view name(static_cast<const char *>(path));
  auto &fault = dcfs::GetTraceFaults().unlink_errno;
  if (name == dcfs::kInstance && fault.has_value()) {
    errno = *fault;
    fault.reset();
    return -1;
  }
  return __real_unlinkat(dirfd, path, flags);
}

int __wrap_mkdirat(int dirfd, const void *absl_nonnull path, mode_t mode) {
  std::string_view name(static_cast<const char *>(path));
  auto &fault = dcfs::GetTraceFaults().mkdir_errno;
  if (name == dcfs::kInstance && fault.has_value()) {
    errno = *fault;
    fault.reset();
    return -1;
  }
  return __real_mkdirat(dirfd, path, mode);
}

ssize_t __wrap_write(int fd, const void *absl_nonnull buf, size_t count) {
  auto &fault = dcfs::GetTraceFaults().write_errno;
  if (fault.has_value()) {
    errno = *fault;
    fault.reset();
    return -1;
  }
  return __real_write(fd, buf, count);
}
}  // extern "C"

namespace dcfs {
namespace {

constexpr std::string_view kHeader =
    "# tracer: nop\n#\n# entries-in-buffer/entries-written: 2/2   #P:1\n#\n";
constexpr std::string_view kGetattr =
    "   statx-7  [000] ..... 1.1: nfs_getattr_exit: error=0 (OK) "
    "fileid=00:2a:3 "
    "fhandle=0x1 type=8 version=1 size=0 cache_validity=0x0 "
    "() nfs_flags=0x0 ()\n";
constexpr std::string_view kLookupRoot =
    "   mount-5  [000] ..... 1.0: nfs4_lookup_root: error=0 (OK) "
    "fileid=00:2a:1 "
    "fhandle=0x2 valid=0x3 (TYPE|MODE)\n";

class NfsStockTraceTest : public testing::Test {
 protected:
  void TearDown() override {
    GetTraceFaults() = TraceFaults();
    EXPECT_EQ(RunNfsStockTrace("disarm"), 0);
  }
};

TEST(SummarizeStockNfsTraceTest, EmptyCaptureIsAnError) {
  // Only the header: the trace file of an armed instance that saw nothing.
  EXPECT_THAT(SummarizeStockNfsTrace(kHeader),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("empty")));
}

TEST(SummarizeStockNfsTraceTest, CaptureWithoutClientGetattrIsAnError) {
  EXPECT_THAT(
      SummarizeStockNfsTrace(absl::StrCat(kHeader, kLookupRoot)),
      StatusIs(absl::StatusCode::kNotFound, HasSubstr("nfs_getattr_exit")));
}

TEST(SummarizeStockNfsTraceTest, CountsEventsAndGetattrs) {
  EXPECT_THAT(
      SummarizeStockNfsTrace(absl::StrCat(kHeader, kLookupRoot, kGetattr)),
      absl_testing::IsOkAndHolds("2 events, 1 nfs_getattr_exit"));
}

TEST(SummarizeStockNfsTraceTest, ReportsOverwrittenEvents) {
  std::string trace = absl::StrCat(
      "# tracer: nop\n#\n# entries-in-buffer/entries-written: 2/9   #P:1\n#\n",
      kLookupRoot, kGetattr);
  EXPECT_THAT(SummarizeStockNfsTrace(trace),
              absl_testing::IsOkAndHolds(
                  "2 events, 1 nfs_getattr_exit, the oldest 7 of 9 "
                  "overwritten"));
}

TEST(SummarizeStockNfsTraceTest, UnreadableHeaderIsAnError) {
  EXPECT_THAT(SummarizeStockNfsTrace(
                  "# entries-in-buffer/entries-written: x/y   #P:1\n"),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(SummarizeStockNfsTraceTest, HeaderWithoutCountsIsAnError) {
  // The header line cut short, or with nothing but blanks after its colon:
  // there are no counts to read, which is an unreadable header and not an
  // empty capture.
  for (std::string_view header :
       {"# entries-in-buffer/entries-written:\n",
        "# entries-in-buffer/entries-written:   \n"}) {
    SCOPED_TRACE(header);
    EXPECT_THAT(SummarizeStockNfsTrace(absl::StrCat(header, kLookupRoot)),
                StatusIs(absl::StatusCode::kInternal,
                         HasSubstr("unreadable trace header")));
  }
}

TEST(SummarizeStockNfsTraceTest, HeaderWithOneCountIsAnError) {
  for (std::string_view counts : {"5", "5/", "/5"}) {
    SCOPED_TRACE(counts);
    EXPECT_THAT(
        SummarizeStockNfsTrace(absl::StrCat(
            "# entries-in-buffer/entries-written: ", counts, "   #P:1\n")),
        StatusIs(absl::StatusCode::kInternal));
  }
}

TEST_F(NfsStockTraceTest, UnknownCommandFails) {
  EXPECT_EQ(RunNfsStockTrace("bogus"), 1);
}

TEST_F(NfsStockTraceTest, CDispatcherUsesTheCountRatherThanATerminator) {
  // No terminator after the selected bytes: treating the whole array as a
  // C string would dispatch "disarm-extra" instead of the counted command.
  constexpr std::string_view command = "disarm-extra";
  EXPECT_EQ(NfsStockTrace(command.data(), std::string_view("disarm").size()),
            0);
  EXPECT_EQ(NfsStockTrace(command.data(), command.size()), 1);
  EXPECT_EQ(NfsStockTrace(command.data(), 0), 1);
}

TEST_F(NfsStockTraceTest, ArmReportsTracefsStatFailure) {
  GetTraceFaults().stat_errno = EACCES;
  EXPECT_EQ(RunNfsStockTrace("arm"), 1);
  EXPECT_EQ(GetTraceFaults().stat_errno, std::nullopt);
}

TEST_F(NfsStockTraceTest, ArmReportsFailureToRemoveTheOldInstance) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 0);
  GetTraceFaults().unlink_errno = EBUSY;
  EXPECT_EQ(RunNfsStockTrace("arm"), 1);
  EXPECT_EQ(GetTraceFaults().unlink_errno, std::nullopt);
}

TEST_F(NfsStockTraceTest, ArmReportsFailureToCreateTheInstance) {
  GetTraceFaults().mkdir_errno = EACCES;
  EXPECT_EQ(RunNfsStockTrace("arm"), 1);
  EXPECT_EQ(GetTraceFaults().mkdir_errno, std::nullopt);
}

TEST_F(NfsStockTraceTest, ArmReportsTraceBufferAllocationFailure) {
  GetTraceFaults().write_errno = ENOMEM;
  EXPECT_EQ(RunNfsStockTrace("arm"), 1);
  EXPECT_EQ(GetTraceFaults().write_errno, std::nullopt);
}

TEST_F(NfsStockTraceTest, ArmEnablesTheClientEventsAndDisarmRemovesThem) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 0);
  EXPECT_THAT(testonly::ReadFileToString(absl::StrCat(
                  kInstance, "/events/nfs/nfs_getattr_exit/enable")),
              absl_testing::IsOkAndHolds("1\n"));
  EXPECT_THAT(testonly::ReadFileToString(
                  absl::StrCat(kInstance, "/events/nfs4/nfs4_getattr/enable")),
              absl_testing::IsOkAndHolds("1\n"));
  // A second arm replaces what a killed earlier run left.
  EXPECT_EQ(RunNfsStockTrace("arm"), 0);
  ASSERT_EQ(RunNfsStockTrace("disarm"), 0);
  EXPECT_THAT(backing::Fstatat(DirFd::Cwd(), kInstance),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(NfsStockTraceTest, FreezeStopsRecording) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 0);
  ASSERT_EQ(RunNfsStockTrace("freeze"), 0);
  EXPECT_THAT(
      testonly::ReadFileToString(absl::StrCat(kInstance, "/tracing_on")),
      absl_testing::IsOkAndHolds("0\n"));
}

TEST_F(NfsStockTraceTest, DumpSucceedsOnAFrozenInstance) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 0);
  ASSERT_EQ(RunNfsStockTrace("freeze"), 0);
  EXPECT_EQ(RunNfsStockTrace("dump"), 0);
}

TEST_F(NfsStockTraceTest, DumpFailsWithoutAnInstance) {
  EXPECT_EQ(RunNfsStockTrace("dump"), 1);
}

TEST_F(NfsStockTraceTest, VerifyFailsWhenNothingWasTraced) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 0);
  ASSERT_EQ(RunNfsStockTrace("freeze"), 0);
  // No NFS mount in this guest, so the armed buffer holds no event: that is
  // not a capture.
  EXPECT_EQ(RunNfsStockTrace("verify"), 1);
}

TEST_F(NfsStockTraceTest, VerifyFailsWithoutAnInstance) {
  EXPECT_EQ(RunNfsStockTrace("verify"), 1);
}

TEST_F(NfsStockTraceTest, DisarmWithoutArmSucceeds) {
  EXPECT_EQ(RunNfsStockTrace("disarm"), 0);
}

}  // namespace
}  // namespace dcfs
