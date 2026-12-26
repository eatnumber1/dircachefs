// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// kOverheads (guest_margin.h) is what guest_margin_boots.txt holds: the
// pages are derived from the kernel's own "Memory:" lines of the measured
// boots, one table entry for each line, none other.
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest_margin.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

// The header line that says what the kernel frees of the initramfs in every
// measured boot (the kernel's "Freeing initrd memory: 27484K"), in KiB.
constexpr std::string_view kFreedHeader = "# Freeing initrd memory: ";
constexpr int64_t kKibPerPage = 4;
constexpr int kMibKib = 1024;

// The number that ends with "K" and is followed by `after` in `line`.
int64_t KibBefore(const std::string &line, const std::string &after) {
  size_t at = line.find(after);
  if (at == std::string::npos) return -1;
  size_t begin = line.rfind(' ', at);
  begin = begin == std::string::npos ? 0 : begin + 1;
  int64_t value = -1;
  if (!absl::SimpleAtoi(line.substr(begin, at - begin), &value)) return -1;
  return value;
}

// The FNV-1a hash (64 bits) of `text`, as 16 hex digits.
std::string Fnv1a64(std::string_view text) {
  constexpr uint64_t kOffsetBasis = 14695981039346656037ULL;
  constexpr uint64_t kPrime = 1099511628211ULL;
  uint64_t hash = kOffsetBasis;
  for (char character : text) {
    hash ^= static_cast<unsigned char>(character);
    hash *= kPrime;
  }
  return absl::StrFormat("%016x", hash);
}

// The boots were measured on the kernel the guests run now: the line of
// guest_margin_boots.txt that names the release and the hash of the
// configuration they were measured on is the one the default kernel has. A
// change of its options (a need provided by every kernel, a new fragment)
// changes the memory a guest has and is red here until the boots are measured
// again and the line is updated with them.
TEST(GuestMarginBootsTest, TheBootsWereMeasuredOnTheKernelOfNow) {
  ASSERT_OK_AND_ASSIGN(
      std::string boots,
      ReadFileToString(TestEnvironmentValue("GUEST_MARGIN_BOOTS")));
  ASSERT_OK_AND_ASSIGN(
      std::string config,
      ReadFileToString(TestEnvironmentValue("GUEST_MARGIN_KERNEL_CONFIG")));
  std::string want = absl::StrCat(
      "# Kernel build: ", TestEnvironmentValue("GUEST_MARGIN_KERNEL_RELEASE"),
      " config-fnv1a64=", Fnv1a64(config));
  std::vector<std::string> lines;
  for (std::string_view row : absl::StrSplit(boots, '\n')) {
    if (absl::StartsWith(row, "# Kernel build: ")) lines.emplace_back(row);
  }
  EXPECT_THAT(lines, testing::ElementsAre(want));
}

TEST(GuestMarginBootsTest, TheTableIsWhatTheMeasuredBootsGive) {
  ASSERT_OK_AND_ASSIGN(
      std::string boots,
      ReadFileToString(TestEnvironmentValue("GUEST_MARGIN_BOOTS")));
  absl::btree_map<std::pair<int, int>, uint64_t> derived;
  int64_t freed_initrd_kib = -1;
  for (std::string_view row : absl::StrSplit(boots, '\n')) {
    if (absl::ConsumePrefix(&row, kFreedHeader)) {
      ASSERT_TRUE(absl::ConsumeSuffix(&row, "K")) << row;
      ASSERT_TRUE(absl::SimpleAtoi(row, &freed_initrd_kib)) << row;
      continue;
    }
    if (row.empty() || row[0] == '#') continue;
    ASSERT_GT(freed_initrd_kib, 0) << "no \"" << kFreedHeader << "\" header";
    std::string line(row);
    std::vector<std::string> fields = absl::StrSplit(line, ' ');
    ASSERT_GT(fields.size(), 3U) << line;
    int mem = 0;
    int cpus = 0;
    ASSERT_TRUE(absl::SimpleAtoi(fields[0], &mem)) << line;
    ASSERT_TRUE(absl::SimpleAtoi(fields[1], &cpus)) << line;
    int64_t reserved = KibBefore(line, "K reserved");
    // "Memory: 212668K/261752K available": the total follows the slash.
    size_t slash = line.find('/');
    ASSERT_NE(slash, std::string::npos) << line;
    int64_t total = KibBefore(line.substr(slash + 1), "K available");
    ASSERT_GE(reserved, freed_initrd_kib) << line;
    ASSERT_GT(total, 0) << line;
    int64_t short_kib = (int64_t{mem} * kMibKib) - total;
    derived[{mem, cpus}] = static_cast<uint64_t>(
        (reserved - freed_initrd_kib + short_kib) / kKibPerPage);
  }
  absl::btree_map<std::pair<int, int>, uint64_t> table;
  for (const MarginOverhead &overhead : kOverheads) {
    table[{overhead.mem_mib, overhead.cpus}] = overhead.pages;
  }
  EXPECT_THAT(table, testing::ContainerEq(derived));
}

}  // namespace
}  // namespace dcfs
