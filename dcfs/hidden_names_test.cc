// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_names.h"

#include <linux/limits.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "absl/strings/str_replace.h"
#include "dcfs/file_handle.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::SizeIs;

constexpr HiddenNameKey kKey = {
    .bytes = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}};
// Any number, types and bytes.
constexpr uint64_t kIno = 0x1234;
constexpr int kHandleType = 0x81;
constexpr std::array<uint8_t, 5> kHandleBytes = {9, 8, 7, 6, 5};
constexpr int kDirectoryType = 2;
constexpr std::array<uint8_t, 3> kDirectoryBytes = {4, 5, 6};
constexpr uint64_t kRandom = 0xfedc'ba98'7654'3210;

HiddenNameFile File() {
  return {
      .ino = kIno,
      .handle = {.handle_type = kHandleType,
                 .bytes = {kHandleBytes.begin(), kHandleBytes.end()}},
      .directory = {.handle_type = kDirectoryType,
                    .bytes = {kDirectoryBytes.begin(), kDirectoryBytes.end()}}};
}

// A later version of dcfs has to know the names that an earlier one left, so
// this value never changes.
TEST(HiddenNameTest, TheNameOfAKeyAFileAndANumberIsFixed) {
  EXPECT_EQ(MakeHiddenName(kKey, File(), kRandom),
            ".dcfs-removed-0000000000001234-fedcba9876543210-26b474e729effaef");
}

TEST(HiddenNameTest, ANameIsOfItsKeyAndItsFileAlone) {
  std::string name = MakeHiddenName(kKey, File(), kRandom);
  EXPECT_TRUE(IsHiddenName(kKey, name, File()));
  EXPECT_TRUE(MayBeHiddenName(name));
  EXPECT_FALSE(MayBeHiddenName(".nfs0000000000001234"));
  HiddenNameFile other = File();
  ++other.ino;
  EXPECT_FALSE(IsHiddenName(kKey, name, other));
  HiddenNameKey other_key = kKey;
  ++other_key.bytes[0];
  EXPECT_FALSE(IsHiddenName(other_key, name, File()));
}

// A copy that a restore made under the old name, and which the server gave the
// inode number of the file that went.
TEST(HiddenNameTest, AnotherFileWithTheSameNumberDoesNotFit) {
  std::string name = MakeHiddenName(kKey, File(), kRandom);
  HiddenNameFile other = File();
  ++other.handle.bytes.back();
  EXPECT_FALSE(IsHiddenName(kKey, name, other));
  other = File();
  ++other.handle.handle_type;
  EXPECT_FALSE(IsHiddenName(kKey, name, other));
}

// A copy of the tree by hard links, cp -al on the server, has the name of a
// leftover with the leftover's file.
TEST(HiddenNameTest, TheSameFileInAnotherDirectoryDoesNotFit) {
  std::string name = MakeHiddenName(kKey, File(), kRandom);
  HiddenNameFile other = File();
  ++other.directory.bytes.back();
  EXPECT_FALSE(IsHiddenName(kKey, name, other));
  other = File();
  ++other.directory.handle_type;
  EXPECT_FALSE(IsHiddenName(kKey, name, other));
}

// The handles have no fixed length: a byte is of one of them.
TEST(HiddenNameTest, AByteOfOneHandleIsNoneOfTheOther) {
  // Without their lengths the two would be the same row of zeros.
  HiddenNameFile file = {
      .ino = kIno, .handle = {.bytes = {0}}, .directory = {}};
  HiddenNameFile other = {
      .ino = kIno, .handle = {}, .directory = {.bytes = {0}}};
  EXPECT_NE(MakeHiddenName(kKey, file, kRandom),
            MakeHiddenName(kKey, other, kRandom));
}

// A file that a program gave such a name is that program's.
TEST(HiddenNameTest, ANameThatIsChangedAnywhereIsNone) {
  std::string name = MakeHiddenName(kKey, File(), kRandom);
  for (size_t i = 0; i < name.size(); ++i) {
    for (char c : {'0', '1', 'x'}) {
      std::string changed = name;
      changed[i] = c;
      EXPECT_EQ(IsHiddenName(kKey, changed, File()), changed == name)
          << changed;
    }
    EXPECT_FALSE(IsHiddenName(kKey, name.substr(0, i), File())) << i;
  }
  EXPECT_FALSE(IsHiddenName(kKey, name + "0", File()));
  std::string upper = absl::StrReplaceAll(name, {{"fedc", "FEDC"}});
  EXPECT_FALSE(IsHiddenName(kKey, upper, File()));
}

TEST(HiddenNameTest, TheLongestNameFitsADirectory) {
  constexpr uint64_t kMost = std::numeric_limits<uint64_t>::max();
  HiddenNameFile file = File();
  file.ino = kMost;
  EXPECT_THAT(MakeHiddenName(kKey, file, kMost),
              SizeIs(::testing::Le(size_t{NAME_MAX})));
}

}  // namespace
}  // namespace dcfs
