// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/base/nfs_stock_trace.h"

#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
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
  std::optional<std::string> trace_path;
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
int __real_openat64(int dirfd, const void *absl_nonnull path, int flags,
                    mode_t mode);

// What the linker's --wrap puts in place of the libc functions (defined
// below, declared here so that each has a prototype).
int __wrap_openat64(int dirfd, const void *absl_nonnull path, int flags,
                    mode_t mode);
int __wrap_fstatat64(int dirfd, const void *absl_nonnull path,
                     struct stat64 *absl_nonnull buf, int flags);
int __wrap_unlinkat(int dirfd, const void *absl_nonnull path, int flags);
int __wrap_mkdirat(int dirfd, const void *absl_nonnull path, mode_t mode);
ssize_t __wrap_write(int fd, const void *absl_nonnull buf, size_t count);

int __wrap_openat64(int dirfd, const void *absl_nonnull path, int flags,
                    mode_t mode) {
  std::string_view name(static_cast<const char *>(path));
  const auto &trace = dcfs::GetTraceFaults().trace_path;
  if (name == "/sys/kernel/tracing/instances/dcfs_nfs_stock/trace" &&
      trace.has_value()) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "openat64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return __real_openat64(dirfd, trace->c_str(), flags, mode);
  }
  return __real_openat64(dirfd, path, flags, mode);
}

int __wrap_fstatat64(int dirfd, const void *absl_nonnull path,
                     struct stat64 *absl_nonnull buf, int flags) {
  std::string_view name(static_cast<const char *>(path));
  auto &fault = dcfs::GetTraceFaults().stat_errno;
  if (name == "/sys/kernel/tracing/instances" && fault.has_value()) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fstatat64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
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
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "unlinkat"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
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
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "mkdirat"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = *fault;
    fault.reset();
    return -1;
  }
  return __real_mkdirat(dirfd, path, mode);
}

ssize_t __wrap_write(int fd, const void *absl_nonnull buf, size_t count) {
  auto &fault = dcfs::GetTraceFaults().write_errno;
  if (fault.has_value()) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "write"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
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

class NfsStockTraceCommandTest : public NfsStockTraceTest,
                                 public testing::WithParamInterface<
                                     bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NfsStockTraceCommandTest, Fails) {
  EXPECT_EQ(RunNfsStockTrace(GetParam().input), 1);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, NfsStockTraceCommandTest,
    testing::Values(bedrock::NamedInput<std::string_view>{"UnknownCommandFails",
                                                          "bogus"},
                    bedrock::NamedInput<std::string_view>{
                        "DumpFailsWithoutAnInstance", "dump"},
                    bedrock::NamedInput<std::string_view>{
                        "VerifyFailsWithoutAnInstance", "verify"}),
    bedrock::CaseName());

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
  EXPECT_THAT(ReadFileToString(absl::StrCat(
                  kInstance, "/events/nfs/nfs_getattr_exit/enable")),
              absl_testing::IsOkAndHolds("1\n"));
  EXPECT_THAT(ReadFileToString(
                  absl::StrCat(kInstance, "/events/nfs4/nfs4_getattr/enable")),
              absl_testing::IsOkAndHolds("1\n"));
  // A second arm replaces what a killed earlier run left.
  EXPECT_EQ(RunNfsStockTrace("arm"), 0);
  ASSERT_EQ(RunNfsStockTrace("disarm"), 0);
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, kInstance),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(NfsStockTraceTest, FreezeStopsRecording) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 0);
  ASSERT_EQ(RunNfsStockTrace("freeze"), 0);
  EXPECT_THAT(ReadFileToString(absl::StrCat(kInstance, "/tracing_on")),
              absl_testing::IsOkAndHolds("0\n"));
}

TEST_F(NfsStockTraceTest, DumpSucceedsOnAFrozenInstance) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 0);
  ASSERT_EQ(RunNfsStockTrace("freeze"), 0);
  EXPECT_EQ(RunNfsStockTrace("dump"), 0);
}

TEST_F(NfsStockTraceTest, VerifyFailsWhenNothingWasTraced) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 0);
  ASSERT_EQ(RunNfsStockTrace("freeze"), 0);
  // No NFS mount in this guest, so the armed buffer holds no event: that is
  // not a capture.
  EXPECT_EQ(RunNfsStockTrace("verify"), 1);
}

TEST_F(NfsStockTraceTest, VerifyPrintsTheFrozenCaptureSummary) {
  // Redirect only the trace open to the parser's stock-event fixture. No NFS
  // mount is needed, and Verify still opens, reads, summarizes and prints it.
  ASSERT_OK_AND_ASSIGN(std::string dir,
                       syscalls::mkdtemp("/tmp/nfs-trace.XXXXXX"));
  absl::Cleanup remove = [&] { RemoveAll(dir); };
  std::string trace_path = absl::StrCat(dir, "/trace");
  ASSERT_OK_AND_ASSIGN(auto trace, BackingOpenat(DirFd::kCwd, trace_path,
                                                 O_CREAT | O_WRONLY, 0600));
  std::string capture = absl::StrCat(kHeader, kLookupRoot, kGetattr);
  ASSERT_THAT(BackingWrite(trace, capture.data(), capture.size()),
              absl_testing::IsOkAndHolds(capture.size()));
  GetTraceFaults().trace_path = trace_path;
  absl::Cleanup reset = [] { GetTraceFaults().trace_path.reset(); };

  ASSERT_OK_AND_ASSIGN(auto saved,
                       BackingOpenat(DirFd::kCwd, "/proc/self/fd/1", O_WRONLY));
  std::string output_path = absl::StrCat(dir, "/output");
  ASSERT_OK_AND_ASSIGN(auto output, BackingOpenat(DirFd::kCwd, output_path,
                                                  O_CREAT | O_WRONLY, 0600));
  ASSERT_EQ(std::fflush(stdout), 0);
  ASSERT_THAT(syscalls::dup2(output, STDOUT_FILENO), absl_testing::IsOk());
  absl::Cleanup restore = [&] {
    EXPECT_EQ(std::fflush(stdout), 0);
    EXPECT_THAT(syscalls::dup2(saved, STDOUT_FILENO), absl_testing::IsOk());
  };
  EXPECT_EQ(RunNfsStockTrace("verify"), 0);
  std::move(restore).Invoke();
  EXPECT_THAT(ReadFileToString(output_path),
              absl_testing::IsOkAndHolds(testing::AllOf(
                  HasSubstr("stock-trace:"), HasSubstr("2 events"),
                  HasSubstr("1 nfs_getattr_exit"))));
}

TEST_F(NfsStockTraceTest, ControlWritesReturnTheFullCount) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 0);
  // Pin the handlers' full-count contract, not write(2)'s general contract:
  // kernel/trace/trace.c:6969,9661 and kernel/trace/trace_events.c:1813
  // (Linux 6.18.58).
  constexpr std::array<std::pair<std::string_view, std::string_view>, 3>
      kControls = {{{"/buffer_size_kb", "1024"},
                    {"/events/nfs/nfs_getattr_exit/enable", "1"},
                    {"/tracing_on", "0"}}};
  for (const auto &[suffix, text] : kControls) {
    SCOPED_TRACE(suffix);
    ASSERT_OK_AND_ASSIGN(
        auto fd, BackingOpenat(DirFd::kCwd, absl::StrCat(kInstance, suffix),
                               O_WRONLY | O_TRUNC));
    EXPECT_THAT(BackingWrite(fd, text.data(), text.size()),
                absl_testing::IsOkAndHolds(text.size()));
  }
}

TEST_F(NfsStockTraceTest, DisarmWithoutArmSucceeds) {
  EXPECT_EQ(RunNfsStockTrace("disarm"), 0);
}

}  // namespace
}  // namespace dcfs
