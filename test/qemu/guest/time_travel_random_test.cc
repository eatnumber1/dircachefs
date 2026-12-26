// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The randomness of a `time-travel=ext` guest (row F1540, the seed step): the
// kernel's own random numbers (the UUIDs and the boot id that
// /proc/sys/kernel/random hands out, from get_random_bytes) and what a
// file system does at a random time (ext4lazyinit starts its first request
// after a delay it draws from get_random_u32_below, fs/ext4/super.c), each
// logged as a `TT-LOG` line. uml_runner boots the target uml_boots times and
// compares the lines: with a seed (`dcfs_seed=` on the command line, the
// default) they are the same bytes, and with uml_seed = None they differ. The
// guest cannot know which: it logs, and checks only what one boot can show.
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/proc_file.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/time_travel_disk.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr std::int64_t kNsPerMillisecond = 1'000'000;
// ext4lazyinit's start delay is under EXT4_DEF_LI_MAX_START_DELAY (5 s); the
// guest watches the disk for twice that. What happens later than this is not
// logged.
constexpr int kWatchSteps = 120;
constexpr int kUuidDraws = 4;
constexpr std::int64_t kWatchStepNs = 100 * kNsPerMillisecond;

// A /proc file's one line, without its newline.
absl::StatusOr<std::string> OneLine(std::string_view path) {
  ASSIGN_OR_RETURN(std::string text, ReadProcFile(path));
  return std::string(absl::StripAsciiWhitespace(text));
}

TEST(TimeTravelRandomTest, TheKernelsRandomNumbersAreLogged) {
  std::vector<std::string> lines;
  // Each read of uuid draws 16 new bytes; boot_id is drawn at its first read.
  for (int draw = 0; draw < kUuidDraws; ++draw) {
    ASSERT_OK_AND_ASSIGN(std::string uuid,
                         OneLine("/proc/sys/kernel/random/uuid"));
    lines.push_back(absl::StrCat("TT-LOG uuid ", uuid));
  }
  ASSERT_OK_AND_ASSIGN(std::string boot_id,
                       OneLine("/proc/sys/kernel/random/boot_id"));
  lines.push_back(absl::StrCat("TT-LOG boot_id ", boot_id));
  EXPECT_NE(lines[0], lines[1]) << "two draws of one boot are not alike";
  for (const std::string &line : lines) absl::PrintF("%s\n", line);
}

// vda is an ext4 the guest's init mounted: the lazy initialisation of its
// inode tables starts after a random delay, and each request it makes moves
// the disk's counters. The test logs the guest's clock at each change of
// /sys/block/vda/stat.
TEST(TimeTravelRandomTest, AMountedExt4WorksAtTheSameGuestTimes) {
  ASSERT_OK_AND_ASSIGN(std::int64_t start, GuestNanoseconds());
  std::string last;
  int changes = 0;
  for (int step = 0; step < kWatchSteps; ++step) {
    ASSERT_OK_AND_ASSIGN(std::string stat, OneLine("/sys/block/vda/stat"));
    if (stat != last) {
      ASSERT_OK_AND_ASSIGN(std::int64_t now, GuestNanoseconds());
      absl::PrintF("TT-LOG vda stat at_ns=%d: %s\n", now - start, stat);
      last = stat;
      ++changes;
    }
    // cannot signal: nothing tells of a change of the disk's counters. The
    // interval, of guest time, bounds how late one is seen, the same in each
    // run.
    ASSERT_THAT(SleepNanoseconds(kWatchStepNs), IsOk());
  }
  EXPECT_GE(changes, 1);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
