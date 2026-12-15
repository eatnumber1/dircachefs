// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The verdicts of guest/memory.sh (guest/memory_verdicts.h) over made-up
// measurements.
#include "test/qemu/guest/memory_verdicts.h"

#include <cstdint>
#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {
namespace {

using Kind = MemoryVerdict::Kind;
using ::testing::HasSubstr;

constexpr int64_t kEntries = 50000;
constexpr int64_t kLimit = 256;
// A find that adds 3125 KiB over 50000 entries costs 64 bytes an entry.
constexpr int64_t kGrew = 3125;
// What kGrew comes to per entry: 3125 KiB * 1024 / 50000.
constexpr int64_t kBytesPerEntry = 64;
// find-grows-rss needs more than a hundredth of a KiB per entry.
constexpr int64_t kEntriesPerKib = 100;
constexpr int64_t kGrewTooMuch = 20000;
constexpr int64_t kGrewTooLittle = 500;
// The first half adds 600 KiB, the second 100 (a sixth).
constexpr int64_t kFresh = 10000;
constexpr int64_t kFirstHalf = 10600;
constexpr int64_t kFirstDropped = 10500;
constexpr int64_t kSecondDropped = 10600;
// The second half adds exactly half of the first (300 of 600).
constexpr int64_t kSecondDroppedAtLimit = 10800;
// The second half adds as much again as the first.
constexpr int64_t kSecondDroppedFull = 11100;
// The numbers of a sanitized run that failed the half bound.
constexpr int64_t kAsanFirstHalf = 16000;
constexpr int64_t kAsanSecondDropped = 14500;

MemoryMeasures Measures() {
  MemoryMeasures m;
  m.entries = kEntries;
  m.grew_kib = kGrew;
  m.bytes_per_inode_limit = kLimit;
  m.rss_fresh = kFresh;
  m.rss_first_half = kFirstHalf;
  m.rss_first_dropped = kFirstDropped;
  m.rss_second_dropped = kSecondDropped;
  return m;
}

MemoryVerdict Named(const MemoryMeasures &m, const std::string &name) {
  for (const MemoryVerdict &v : MemoryVerdicts(m)) {
    if (v.name == name) return v;
  }
  ADD_FAILURE() << "no verdict " << name;
  return {};
}

TEST(MemoryVerdictsTest, TheVerdictsComeInTheOrderOfTheScript) {
  std::vector<std::string> names;
  for (const MemoryVerdict &v : MemoryVerdicts(Measures())) {
    names.push_back(v.name);
  }
  EXPECT_THAT(names, testing::ElementsAre("find-grows-rss", "bytes-per-inode",
                                          "second-tree"));
}

TEST(MemoryVerdictsTest, BytesPerInodeIsWhatTheFindAddedOverTheEntries) {
  EXPECT_EQ(BytesPerInode(Measures()), kBytesPerEntry);
}

TEST(MemoryVerdictsTest, AHealthyPlainRunPassesEveryVerdict) {
  for (const MemoryVerdict &v : MemoryVerdicts(Measures())) {
    EXPECT_EQ(v.kind, Kind::kPass) << v.name << ": " << v.reason;
  }
}

TEST(MemoryVerdictsTest, FindGrowsRssFailsWhenTheFindAddedNoMemory) {
  MemoryMeasures m = Measures();
  m.grew_kib = kGrewTooLittle;
  MemoryVerdict v = Named(m, "find-grows-rss");
  EXPECT_EQ(v.kind, Kind::kFail);
  EXPECT_EQ(v.reason, "RSS grew only 500 KiB over 50000 entries");
}

TEST(MemoryVerdictsTest, FindGrowsRssNeedsMoreThanAHundredthOfAKibPerEntry) {
  MemoryMeasures m = Measures();
  m.grew_kib = kEntries / kEntriesPerKib;
  EXPECT_EQ(Named(m, "find-grows-rss").kind, Kind::kFail);
  m.grew_kib = (kEntries / kEntriesPerKib) + 1;
  EXPECT_EQ(Named(m, "find-grows-rss").kind, Kind::kPass);
}

TEST(MemoryVerdictsTest, BytesPerInodeFailsOverTheLimitInAPlainBuild) {
  MemoryMeasures m = Measures();
  m.grew_kib = kGrewTooMuch;
  MemoryVerdict v = Named(m, "bytes-per-inode");
  EXPECT_EQ(v.kind, Kind::kFail);
  EXPECT_EQ(v.reason, "409 bytes per entry (limit 256)");
}

TEST(MemoryVerdictsTest, BytesPerInodePassesAtTheLimit) {
  MemoryMeasures m = Measures();
  m.bytes_per_inode_limit = kBytesPerEntry;
  EXPECT_EQ(Named(m, "bytes-per-inode").kind, Kind::kPass);
  m.bytes_per_inode_limit = kBytesPerEntry - 1;
  EXPECT_EQ(Named(m, "bytes-per-inode").kind, Kind::kFail);
}

TEST(MemoryVerdictsTest, BytesPerInodeIsSkippedUnderAsan) {
  MemoryMeasures m = Measures();
  m.asan = true;
  m.grew_kib = kGrewTooMuch;
  MemoryVerdict v = Named(m, "bytes-per-inode");
  EXPECT_EQ(v.kind, Kind::kSkip);
  EXPECT_EQ(v.reason,
            "ASan: 409 bytes per entry depends on the sanitizer's allocator, "
            "not asserted");
}

TEST(MemoryVerdictsTest, SecondTreePassesWhenTheSecondHalfAddsLittle) {
  EXPECT_EQ(Named(Measures(), "second-tree").kind, Kind::kPass);
}

TEST(MemoryVerdictsTest, SecondTreePassesAtExactlyHalf) {
  MemoryMeasures m = Measures();
  m.rss_second_dropped = kSecondDroppedAtLimit;
  EXPECT_EQ(Named(m, "second-tree").kind, Kind::kPass);
}

TEST(MemoryVerdictsTest, SecondTreeFailsWhenForgetLeavesTheFirstHalfBehind) {
  MemoryMeasures m = Measures();
  m.rss_second_dropped = kSecondDroppedFull;
  MemoryVerdict v = Named(m, "second-tree");
  EXPECT_EQ(v.kind, Kind::kFail);
  EXPECT_EQ(v.reason,
            "second half added 600 KiB after the first drop; the first half "
            "added 600 KiB (limit: half): FORGET does not release per-inode "
            "state");
}

TEST(MemoryVerdictsTest, SecondTreeIsSkippedUnderAsanWhateverTheNumbers) {
  MemoryMeasures m = Measures();
  m.asan = true;
  m.rss_first_half = kAsanFirstHalf;
  m.rss_second_dropped = kAsanSecondDropped;
  MemoryVerdict v = Named(m, "second-tree");
  EXPECT_EQ(v.kind, Kind::kSkip);
  EXPECT_THAT(v.reason, HasSubstr("ASan"));
  m.rss_second_dropped = kSecondDroppedFull;
  EXPECT_EQ(Named(m, "second-tree").kind, Kind::kSkip);
}

TEST(MemoryVerdictsTest, FormatIsTheTestLineOfLibSh) {
  EXPECT_EQ(FormatVerdict({"a", Kind::kPass, ""}), "TEST a PASS\n");
  EXPECT_EQ(FormatVerdict({"a", Kind::kFail, "why"}), "TEST a FAIL (why)\n");
  EXPECT_EQ(FormatVerdict({"a", Kind::kSkip, "why"}), "TEST a SKIP (why)\n");
}

}  // namespace
}  // namespace dcfs::testonly
