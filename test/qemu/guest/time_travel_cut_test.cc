// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A power cut and the boot after it (row F1540 b2): two O_DIRECT writes to
// raw /dev/vda, then an fsync, whose flush is the request the target's cut
// names (`cut at disk 0 flush 0 keep {disk 0 write 1}`). The cut boot never
// returns from the fsync; the boot after it (kUmlAfterCutWord) reads vda
// and finds the second write's data and not the first's: neither was
// flushed, and the cut kept the second alone.
#include <fcntl.h>

#include <cstddef>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/cut_boot.h"
#include "test/qemu/guest/cut_arm.h"
#include "test/qemu/guest/time_travel_disk.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Each;

// O_DIRECT's alignment for a buffer.
constexpr std::size_t kAlignment = 4096;
constexpr std::byte kFirstData{0x41};
constexpr std::byte kSecondData{0x42};

struct FreeDeleter {
  void operator()(std::byte *pointer) const { std::free(pointer); }
};

// Whether this boot starts from a cut boot's images.
absl::StatusOr<bool> AfterCut() {
  ASSIGN_OR_RETURN(std::string cmdline, ReadProcFile("/proc/cmdline"));
  std::vector<std::string_view> words =
      absl::StrSplit(cmdline, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  return absl::c_linear_search(words, kUmlAfterCutWord);
}

TEST(TimeTravelCutTest, TheCutKeepsTheSecondUnflushedWriteAlone) {
  ASSERT_OK_AND_ASSIGN(bool after_cut, AfterCut());
  ASSERT_OK_AND_ASSIGN(FileDescriptor disk,
                       syscalls::open(kFirstDisk, O_RDWR | O_DIRECT));
  std::unique_ptr<std::byte, FreeDeleter> buffer(
      static_cast<std::byte *>(std::aligned_alloc(kAlignment, kRequestBytes)));
  std::span<std::byte> block = SpanOf(buffer.get(), kRequestBytes);
  if (after_cut) {
    ASSERT_THAT(BackingPread(disk, block.data(), block.size(), 0),
                IsOkAndHolds(kRequestBytes));
    EXPECT_THAT(block, Each(std::byte{0})) << "write 0 was not kept";
    ASSERT_THAT(BackingPread(disk, block.data(), block.size(), kRequestBytes),
                IsOkAndHolds(kRequestBytes));
    EXPECT_THAT(block, Each(kSecondData)) << "write 1 was kept";
    return;
  }
  absl::c_fill(block, kFirstData);
  ASSERT_THAT(BackingPwrite(disk, block.data(), block.size(), 0),
              IsOkAndHolds(kRequestBytes));
  absl::c_fill(block, kSecondData);
  ASSERT_THAT(BackingPwrite(disk, block.data(), block.size(), kRequestBytes),
              IsOkAndHolds(kRequestBytes));
  // The fsync's flush is disk 0's flush 0: the power fails as it goes out.
  ASSERT_THAT(ArmCut(), IsOk());
  EXPECT_THAT(BackingFsync(disk), IsOk());
  ADD_FAILURE() << "the power was not cut at the fsync's flush";
}

}  // namespace
}  // namespace dcfs
