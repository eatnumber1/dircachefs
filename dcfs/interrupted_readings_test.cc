// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/interrupted_readings.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::Optional;
using ::testing::Property;

// A reading that takes `bytes` for its names.
DirectoryNames Names(size_t bytes) {
  DirectoryNames names(FileDescriptor(), /*epoch=*/0);
  names.AddPart(std::vector<uint64_t>(bytes / sizeof(uint64_t)));
  return names;
}

constexpr size_t kPart = size_t{64} << 10;
constexpr size_t kEach = kPart + InterruptedReadings::kBytesEach;

TEST(InterruptedReadingsTest, AReadingIsTakenOnce) {
  InterruptedReadings readings;
  readings.Leave(1, Names(kPart));
  EXPECT_THAT(readings.EpochOf(1), Optional(0));
  EXPECT_EQ(readings.EpochOf(2), std::nullopt);
  EXPECT_FALSE(readings.Take(2).has_value());
  std::optional<DirectoryNames> taken = readings.Take(1);
  EXPECT_THAT(taken, Optional(Property(&DirectoryNames::bytes, kPart)));
  EXPECT_FALSE(readings.Take(1).has_value());
  EXPECT_TRUE(readings.empty());
}

// Two requests of one directory: the later place counts.
TEST(InterruptedReadingsTest, ADirectoryHasOne) {
  InterruptedReadings readings;
  readings.Leave(1, Names(kPart));
  readings.Leave(1, Names(2 * kPart));
  std::optional<DirectoryNames> taken = readings.Take(1);
  EXPECT_THAT(taken, Optional(Property(&DirectoryNames::bytes, 2 * kPart)));
  EXPECT_TRUE(readings.empty());
}

TEST(InterruptedReadingsTest, HearsOfTheChangesOfItsDirectoryAlone) {
  InterruptedReadings readings;
  readings.Leave(1, Names(kPart));
  readings.Changed(1, "b");
  readings.Changed(1, "a");
  readings.Changed(1, "b");
  readings.Changed(2, "c");
  std::optional<DirectoryNames> taken = readings.Take(1);
  EXPECT_THAT(taken, Optional(Property(&DirectoryNames::changed,
                                       ElementsAre("a", "b"))));
}

TEST(InterruptedReadingsTest, PastTheBoundTheOneLeftTheLongestAgoGoes) {
  constexpr int64_t kThird = 3;
  InterruptedReadings readings(2 * kEach);
  readings.Leave(1, Names(kPart));
  readings.Leave(2, Names(kPart));
  // Used again, so 2 is the oldest.
  readings.Leave(1, readings.Take(1).value_or(Names(0)));
  readings.Leave(kThird, Names(kPart));
  EXPECT_FALSE(readings.Take(2).has_value());
  EXPECT_TRUE(readings.Take(1).has_value());
  EXPECT_TRUE(readings.Take(kThird).has_value());
}

// Or a program that lists a directory larger than the bound would not come to
// its end.
TEST(InterruptedReadingsTest, TheLastOneStaysHoweverLarge) {
  InterruptedReadings readings(kEach);
  readings.Leave(1, Names(kPart));
  readings.Leave(2, Names(2 * kEach));
  EXPECT_FALSE(readings.Take(1).has_value());
  EXPECT_TRUE(readings.Take(2).has_value());
}

// Nobody may ever come back for it.
TEST(InterruptedReadingsTest, ButNotUnderChangesWithoutEnd) {
  InterruptedReadings readings(kEach);
  readings.Leave(1, Names(kPart));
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
