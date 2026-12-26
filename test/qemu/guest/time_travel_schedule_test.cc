// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which of an O_DIRECT write and read of vda completes first under
// `time-travel=ext` (row F1540, step 9), as the target's schedule says: Linux
// AIO submits both from one thread and returns the events in the order they
// finished (the device's used ring). The write takes twice the read's
// latency, so the read is first unless the schedule says otherwise; both
// targets' rules put the write first. `--submit=write-first|read-first`
// says which is submitted first. The numbers count requests since boot: the
// probe makes 0, so the test checks that its own are 1 and 2. The target also
// passes `--time-travel`.
#include <fcntl.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/time_travel_disk.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// The requests the guest has made by the time the test starts: the probe's
// read of the partition table of vda.
constexpr std::uint64_t kRequestsBeforeTheTest = 1;
// Fields of /sys/block/vda/stat (Documentation/block/stat.rst): reads and
// writes completed, and flushes completed.
constexpr std::size_t kReadsField = 0;
constexpr std::size_t kWritesField = 4;
constexpr std::size_t kFlushesField = 15;
constexpr std::size_t kFieldCount = 16;
// O_DIRECT's alignment for a buffer.
constexpr std::size_t kAlignment = 4096;
constexpr std::uint64_t kWriteTag = 1;
constexpr std::uint64_t kReadTag = 2;
constexpr std::uint64_t kRequests = 2;

bool built_for_time_travel = false;
// `--submit=write-first` or `read-first`.
bool write_submitted_first = false;

struct FreeDeleter {
  void operator()(std::byte *pointer) const { std::free(pointer); }
};

// The requests vda has completed since boot.
absl::StatusOr<std::uint64_t> RequestsCompleted() {
  ASSIGN_OR_RETURN(std::string text, ReadProcFile("/sys/block/vda/stat"));
  std::vector<std::uint64_t> fields;
  for (std::string_view word :
       absl::StrSplit(text, absl::ByAsciiWhitespace(), absl::SkipEmpty())) {
    std::uint64_t value = 0;
    if (!absl::SimpleAtoi(word, &value)) {
      return absl::InvalidArgumentError(absl::StrCat("vda/stat: ", text));
    }
    fields.push_back(value);
  }
  if (fields.size() < kFieldCount) {
    return absl::InvalidArgumentError("short /sys/block/vda/stat");
  }
  return fields[kReadsField] + fields[kWritesField] + fields[kFlushesField];
}

TEST(TimeTravelScheduleTest, TheCompletionOrderFollowsTheSchedule) {
  if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
  ASSERT_OK_AND_ASSIGN(std::uint64_t before, RequestsCompleted());
  ASSERT_EQ(before, kRequestsBeforeTheTest)
      << "the schedule numbers the requests since boot; the guest made a "
         "different number before the test";
  ASSERT_OK_AND_ASSIGN(FileDescriptor disk,
                       syscalls::open(kFirstDisk, O_RDWR | O_DIRECT));
  std::unique_ptr<std::byte, FreeDeleter> write_buffer(
      static_cast<std::byte *>(std::aligned_alloc(kAlignment, kRequestBytes)));
  std::unique_ptr<std::byte, FreeDeleter> read_buffer(
      static_cast<std::byte *>(std::aligned_alloc(kAlignment, kRequestBytes)));
  std::ranges::fill(SpanOf(write_buffer.get(), kRequestBytes), std::byte{0});
  ASSERT_OK_AND_ASSIGN(std::uint64_t context, IoSetup(kRequests));
  auto submit_write = [&] {
    return IoSubmitWrite(
        context, disk, SpanOf(write_buffer.get(), kRequestBytes), 0, kWriteTag);
  };
  auto submit_read = [&] {
    return IoSubmitRead(context, disk, SpanOf(read_buffer.get(), kRequestBytes),
                        kRequestBytes, kReadTag);
  };
  if (write_submitted_first) {
    ASSERT_THAT(submit_write(), IsOk());
    ASSERT_THAT(submit_read(), IsOk());
  } else {
    ASSERT_THAT(submit_read(), IsOk());
    ASSERT_THAT(submit_write(), IsOk());
  }
  // Both are in flight; the events come in the order they finish.
  ASSERT_OK_AND_ASSIGN(std::vector<IoEvent> events,
                       IoGetevents(context, kRequests, kRequests));
  ASSERT_THAT(IoDestroy(context), IsOk());
  ASSERT_EQ(events.size(), kRequests);
  EXPECT_EQ(events[0].result, static_cast<std::int64_t>(kRequestBytes));
  EXPECT_EQ(events[1].result, static_cast<std::int64_t>(kRequestBytes));
  ASSERT_OK_AND_ASSIGN(std::uint64_t after, RequestsCompleted());
  EXPECT_EQ(after, before + kRequests);

  absl::PrintF("SCHEDULE-ORDER %s completed first\n",
               events[0].tag == kWriteTag ? "write" : "read");
  EXPECT_EQ(events[0].tag, kWriteTag);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  for (std::string_view argument :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    if (argument == "--time-travel") dcfs::built_for_time_travel = true;
    if (argument == "--submit=write-first") {
      dcfs::write_submitted_first = true;
    }
  }
  return RUN_ALL_TESTS();
}
