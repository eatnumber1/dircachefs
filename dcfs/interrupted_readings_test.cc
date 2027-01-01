// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/interrupted_readings.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::Pointee;
using ::testing::Property;
using ::testing::SizeIs;

// A reading that takes `bytes` for its names.
DirectoryNames Names(size_t bytes) {
  DirectoryNames names(FileDescriptor(), /*epoch=*/0);
  names.AddPart(std::vector<uint64_t>(bytes / sizeof(uint64_t)));
  return names;
}

// A request reads such a one of `dir` and leaves it.
void Leave(InterruptedReadings &readings, int64_t dir, size_t bytes) {
  readings.Leave(dir, readings.Begin(dir, Names(bytes)));
}

constexpr size_t kPart = size_t{64} << 10;
constexpr size_t kEach = kPart + InterruptedReadings::kBytesEach;

TEST(InterruptedReadingsTest, AReadingIsTakenOnce) {
  InterruptedReadings readings;
  Leave(readings, 1, kPart);
  EXPECT_THAT(readings.EpochOf(1), Optional(0));
  EXPECT_EQ(readings.EpochOf(2), std::nullopt);
  EXPECT_EQ(readings.Take(2), nullptr);
  InterruptedReadings::InUse taken = readings.Take(1);
  EXPECT_THAT(taken, Pointee(Property(&DirectoryNames::bytes, kPart)));
  EXPECT_EQ(readings.Take(1), nullptr);
  EXPECT_TRUE(readings.empty());
}

// Two requests of one directory: the later place counts.
TEST(InterruptedReadingsTest, ADirectoryHasOne) {
  InterruptedReadings readings;
  Leave(readings, 1, kPart);
  Leave(readings, 1, 2 * kPart);
  InterruptedReadings::InUse taken = readings.Take(1);
  EXPECT_THAT(taken, Pointee(Property(&DirectoryNames::bytes, 2 * kPart)));
  EXPECT_TRUE(readings.empty());
}

TEST(InterruptedReadingsTest, HearsOfTheChangesOfItsDirectoryAlone) {
  InterruptedReadings readings;
  Leave(readings, 1, kPart);
  readings.Changed(1, "b");
  readings.Changed(1, "a");
  readings.Changed(1, "b");
  readings.Changed(2, "c");
  InterruptedReadings::InUse taken = readings.Take(1);
  EXPECT_THAT(taken, Pointee(Property(&DirectoryNames::changed,
                                      ElementsAre("a", "b"))));
}

// One that a request uses does too, new or gone on with, and each of two (row
// F4161). No proof, and none tried: formal/listing_two.tla has the rule, and
// this that the code follows it.
TEST(InterruptedReadingsTest, HearsOfChangesWhileARequestUsesIt) {
  InterruptedReadings readings;
  Leave(readings, 1, kPart);
  InterruptedReadings::InUse taken = readings.Take(1);
  InterruptedReadings::InUse begun = readings.Begin(1, Names(kPart));
  InterruptedReadings::InUse other = readings.Begin(2, Names(kPart));
  readings.Changed(1, "a");
  EXPECT_THAT(taken->changed(), ElementsAre("a"));
  EXPECT_THAT(begun->changed(), ElementsAre("a"));
  EXPECT_THAT(other->changed(), IsEmpty());
  readings.Leave(1, std::move(taken));
  readings.Changed(1, "b");
  EXPECT_THAT(readings.Take(1), Pointee(Property(&DirectoryNames::changed,
                                                 ElementsAre("a", "b"))));
}

// Dropped while a request uses it, it says so and is not left. No proof, and
// none tried: formal/listing_two.tla has the rule, and this that the code
// follows it.
TEST(InterruptedReadingsTest, OneDroppedInUseIsNotLeft) {
  InterruptedReadings readings(kEach);
  InterruptedReadings::InUse names = readings.Begin(1, Names(kPart));
  readings.Drop(2);
  EXPECT_FALSE(names->is_dropped());
  readings.Drop(1);
  EXPECT_TRUE(names->is_dropped());
  readings.Leave(1, std::move(names));
  EXPECT_TRUE(readings.empty());

  // So is one with more changed names than the bound.
  names = readings.Begin(1, Names(kPart));
  readings.Changed(1, std::string(kEach, 'n'));
  EXPECT_TRUE(names->is_dropped());
  // It takes no more memory for the changes that follow.
  readings.Changed(1, "later");
  EXPECT_THAT(names->changed(), SizeIs(1));
}

TEST(InterruptedReadingsTest, PastTheBoundTheOneLeftTheLongestAgoGoes) {
  constexpr int64_t kThird = 3;
  InterruptedReadings readings(2 * kEach);
  Leave(readings, 1, kPart);
  Leave(readings, 2, kPart);
  // Used again, so 2 is the oldest.
  InterruptedReadings::InUse again = readings.Take(1);
  ASSERT_NE(again, nullptr);
  readings.Leave(1, std::move(again));
  Leave(readings, kThird, kPart);
  EXPECT_EQ(readings.Take(2), nullptr);
  EXPECT_NE(readings.Take(1), nullptr);
  EXPECT_NE(readings.Take(kThird), nullptr);
}

// Or a program that lists a directory larger than the bound would not come to
// its end.
TEST(InterruptedReadingsTest, TheLastOneStaysHoweverLarge) {
  InterruptedReadings readings(kEach);
  Leave(readings, 1, kPart);
  Leave(readings, 2, 2 * kEach);
  EXPECT_EQ(readings.Take(1), nullptr);
  EXPECT_NE(readings.Take(2), nullptr);
}

// Nobody may ever come back for it.
TEST(InterruptedReadingsTest, ButNotUnderChangesWithoutEnd) {
  InterruptedReadings readings(kEach);
  Leave(readings, 1, kPart);
  constexpr size_t kLongName = 1024;
  std::string name(kLongName, 'n');
  readings.Changed(1, name);
  EXPECT_FALSE(readings.empty());
  for (size_t i = 0; i < kEach / name.size(); ++i) {
    readings.Changed(1, absl::StrCat(name, i));
  }
  EXPECT_TRUE(readings.empty());
}

}  // namespace
}  // namespace dcfs
