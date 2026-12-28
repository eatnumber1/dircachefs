// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The text of a disk's counters. Which disks are read, and what is told when
// one cannot be, is proved over a sysfs of its own
// (tools/parser_proof/proof_only/harness_disk_counters.cc).
#include "dcfs/disk_counters.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/proved_test.h"
#include "gtest/gtest.h"  // NOLINT(misc-include-cleaner): not in the proof

namespace dcfs {
namespace {

// The counters of Linux 5.5 and later, and up to which of them dcfs reads
// (Documentation/block/stat.rst).
constexpr size_t kFields = 17;
constexpr size_t kNeeded = 16;
// Each is written as one digit, as "%8lu" pads it, or shorter.
constexpr size_t kWidth = 3;

// A stat file whose counters are any digits below eight.
struct StatFile {
  std::array<uint64_t, kFields> counters = {};
  std::array<char, (kFields * kWidth) + 1> text = {};

  std::string_view First(size_t fields) const {
    return {text.data(), fields * kWidth};
  }
};

StatFile AnyStatFile() {
  constexpr size_t kDigitBits = 3;
  uint64_t digits = Any64("counters");
  StatFile file;
  file.text.fill(' ');
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < kFields; ++i) {
    file.counters[i] = (digits >> (i * kDigitBits)) % (1U << kDigitBits);
    file.text[(i * kWidth) + 2] = static_cast<char>('0' + file.counters[i]);
  }
  file.text.back() = '\n';
  return file;
}

void ExpectTheSum(const DiskIos &ios, const StatFile &file) {
  const auto &[reads, read_merges, read_sectors, read_ticks, writes,
               write_merges, write_sectors, write_ticks, in_flight, io_ticks,
               in_queue, discards, discard_merges, discard_sectors,
               discard_ticks, flushes, flush_ticks] = file.counters;
  EXPECT_EQ(ios.completed, reads + writes + discards + flushes);
  EXPECT_EQ(ios.in_flight, in_flight != 0);
  SOMETIMES(ios.in_flight);
  SOMETIMES(!ios.in_flight);
}

// The reads, writes, discards and flushes that the disk completed count, and
// whether anything is in flight.
PROVED_TEST(ParseDiskStatTest, AddsWhatTheDiskCompleted) {
  StatFile file = AnyStatFile();
  absl::StatusOr<DiskIos> ios =
      ParseDiskStat(std::string_view(file.text.data(), file.text.size()));
  EXPECT_TRUE(ios.ok());
  if (ios.ok()) ExpectTheSum(*ios, file);
}

// A text with fewer counters is refused, as is one in which something else
// stands before the last that dcfs reads.
// (`file` is a copy.)
template <size_t kCount>
void FirstFieldsAreRead(StatFile file, char other) {
  absl::StatusOr<DiskIos> some = ParseDiskStat(file.First(kCount));
  EXPECT_EQ(some.ok(), kCount >= kNeeded);
  if (!some.ok()) EXPECT_TRUE(absl::IsInvalidArgument(some.status()));
  file.text[(kCount * kWidth) + 2] = other;
  absl::StatusOr<DiskIos> broken = ParseDiskStat(file.First(kFields));
  EXPECT_EQ(broken.ok(), kCount >= kNeeded);
  if (!broken.ok()) EXPECT_TRUE(absl::IsInvalidArgument(broken.status()));
  SOMETIMES(broken.ok());
  SOMETIMES(!broken.ok());
}

PROVED_TEST(ParseDiskStatTest, RefusesATextOfFewerCounters) {
  constexpr uint32_t kMostAscii = 0x7f;
  StatFile file = AnyStatFile();
  auto other = static_cast<char>(Any32UpTo("other", kMostAscii));
  bool digit = other >= '0' && other <= '9';
  if (other == ' ' || other == '\n' || digit) return;
  [&]<size_t... kCounts>(std::index_sequence<kCounts...>) {
    (FirstFieldsAreRead<kCounts>(file, other), ...);
  }(std::make_index_sequence<kFields>());
}

}  // namespace
}  // namespace dcfs
