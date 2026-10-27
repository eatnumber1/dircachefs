// SPDX-License-Identifier: MIT
#include "tools/nfs_stock_trace.h"

#include <string>
#include <string_view>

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

constexpr std::string_view kHeader =
    "# tracer: nop\n#\n# entries-in-buffer/entries-written: 2/2   #P:1\n#\n";
constexpr std::string_view kGetattr =
    "   statx-7  [000] ..... 1.1: nfs_getattr_exit: error=0 (OK) "
    "fileid=00:2a:3 "
    "fhandle=0x1 type=8 version=1 size=0 cache_validity=0x0 "
    "(INVALID_BTIME) nfs_flags=0x0 ()\n";
constexpr std::string_view kLookupRoot =
    "   mount-5  [000] ..... 1.0: nfs4_lookup_root: error=0 (OK) "
    "fileid=00:2a:1 "
    "fhandle=0x2 valid=0x3 (BTIME)\n";

class NfsStockTraceTest : public testing::Test {
 protected:
  void TearDown() override { EXPECT_EQ(RunNfsStockTrace("disarm"), 0); }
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

TEST_F(NfsStockTraceTest, DisarmWithoutArmSucceeds) {
  EXPECT_EQ(RunNfsStockTrace("disarm"), 0);
}

}  // namespace
}  // namespace dcfs
