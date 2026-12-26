// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Two disks' writes racing under `time-travel=ext` (row F1540): AIO submits an
// O_DIRECT write of vda and then one of vdb, and returns the events in the
// order they finished. The latencies are equal, so vda's is first unless the
// rule `order disk 1 write 0 before disk 0 write 0` says otherwise; it names
// the requests by disk, kind and ordinal, across two devices. `--second-first`
// says the target has the rule. The target also passes `--time-travel`.
// (A write racing the flush after it on one disk is not visible this way: the
// held write completes at the flush's instant, and fdatasync(2) returns with
// the write's event already in the ring.)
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

// Field of /sys/block/NAME/stat (Documentation/block/stat.rst): writes
// completed.
constexpr std::size_t kWritesField = 4;
constexpr std::size_t kFieldCount = 16;
constexpr std::size_t kAlignment = 4096;
constexpr char kSecondDisk[] = "/dev/vdb";
constexpr std::uint64_t kFirstDiskTag = 1;
constexpr std::uint64_t kSecondDiskTag = 2;
constexpr std::uint64_t kRequests = 2;

bool built_for_time_travel = false;
// The target's schedule has the second disk's write complete first.
bool second_first = false;

struct FreeDeleter {
  void operator()(std::byte *pointer) const { std::free(pointer); }
};

// The writes the disk vd<letter> has completed since boot. The path names the
// disk by its kernel name, which tools/test_needs_test.cc reads as the need
// virtio_disk_names.
absl::StatusOr<std::uint64_t> WritesCompleted(char letter) {
  std::string d(1, letter);
  std::string name = absl::StrCat("vd", d);
  std::string path = absl::StrCat("/sys/block/vd", d, "/stat");
  ASSIGN_OR_RETURN(std::string text, ReadProcFile(path));
  std::vector<std::uint64_t> fields;
  for (std::string_view word :
       absl::StrSplit(text, absl::ByAsciiWhitespace(), absl::SkipEmpty())) {
    std::uint64_t value = 0;
    if (!absl::SimpleAtoi(word, &value)) {
      return absl::InvalidArgumentError(absl::StrCat(name, "/stat: ", text));
    }
    fields.push_back(value);
  }
  if (fields.size() < kFieldCount) {
    return absl::InvalidArgumentError(absl::StrCat("short ", name, "/stat"));
  }
  return fields[kWritesField];
}

TEST(TimeTravelCrossDiskTest, TheCompletionOrderFollowsTheRuleAcrossDisks) {
  if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
  // The rule counts the writes of each disk since boot: neither has had one.
  ASSERT_OK_AND_ASSIGN(std::uint64_t first_before, WritesCompleted('a'));
  ASSERT_OK_AND_ASSIGN(std::uint64_t second_before, WritesCompleted('b'));
  ASSERT_EQ(first_before, 0u);
  ASSERT_EQ(second_before, 0u);
  ASSERT_OK_AND_ASSIGN(FileDescriptor first,
                       syscalls::open(kFirstDisk, O_RDWR | O_DIRECT));
  ASSERT_OK_AND_ASSIGN(FileDescriptor second,
                       syscalls::open(kSecondDisk, O_RDWR | O_DIRECT));
  std::unique_ptr<std::byte, FreeDeleter> buffer(
      static_cast<std::byte *>(std::aligned_alloc(kAlignment, kRequestBytes)));
  std::ranges::fill(SpanOf(buffer.get(), kRequestBytes), std::byte{0});
  ASSERT_OK_AND_ASSIGN(std::uint64_t context, IoSetup(kRequests));
  ASSERT_THAT(IoSubmitWrite(context, first, SpanOf(buffer.get(), kRequestBytes),
                            0, kFirstDiskTag),
              IsOk());
  ASSERT_THAT(
      IoSubmitWrite(context, second, SpanOf(buffer.get(), kRequestBytes), 0,
                    kSecondDiskTag),
      IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<IoEvent> events,
                       IoGetevents(context, kRequests, kRequests));
  ASSERT_THAT(IoDestroy(context), IsOk());
  ASSERT_EQ(events.size(), kRequests);
  EXPECT_EQ(events[0].result, static_cast<std::int64_t>(kRequestBytes));
  EXPECT_EQ(events[1].result, static_cast<std::int64_t>(kRequestBytes));
  absl::PrintF("CROSS-DISK %s write completed first\n",
               events[0].tag == kFirstDiskTag ? "vda" : "vdb");
  EXPECT_EQ(events[0].tag, second_first ? kSecondDiskTag : kFirstDiskTag);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  for (std::string_view argument :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    if (argument == "--time-travel") dcfs::built_for_time_travel = true;
    if (argument == "--second-first") dcfs::second_first = true;
  }
  return RUN_ALL_TESTS();
}
