// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dirents.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dcfs/span_of.h"
#include "dcfs/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr size_t kNameAt = offsetof(syscalls::linux_dirent64, d_name);
constexpr size_t kReclenAt = offsetof(syscalls::linux_dirent64, d_reclen);
constexpr size_t kAlign = 8;  // the kernel pads each record to this

// One record as the kernel writes it: the head, the name, a NUL, and padding
// to the alignment (or to `reclen` if that is given, however wrong).
void Append(std::vector<char> &buffer, std::string_view name,
            size_t reclen = 0) {
  if (reclen == 0) {
    reclen = (kNameAt + name.size() + 1 + kAlign - 1) / kAlign * kAlign;
  }
  size_t at = buffer.size();
  buffer.resize(at + std::max(reclen, kNameAt + name.size() + 1));
  Store(std::span<char>(buffer).subspan(at + kReclenAt),
        static_cast<uint16_t>(reclen));
  std::ranges::copy(name,
                    std::span<char>(buffer).subspan(at + kNameAt).begin());
}

std::vector<std::string> Names(const std::vector<char> &buffer) {
  std::vector<std::string> names;
  ForEachDirentName(buffer,
                    [&](std::string_view name) { names.emplace_back(name); });
  return names;
}

TEST(DirentsTest, VisitsEachNameInOrder) {
  std::vector<char> buffer;
  Append(buffer, "a");
  Append(buffer, "a_longer_name_that_pads");
  Append(buffer, "b");
  EXPECT_THAT(Names(buffer), ElementsAre("a", "a_longer_name_that_pads", "b"));
}

TEST(DirentsTest, LeavesOutDotAndDotDot) {
  std::vector<char> buffer;
  Append(buffer, ".");
  Append(buffer, "..");
  Append(buffer, "x");
  Append(buffer, "...");
  EXPECT_THAT(Names(buffer), ElementsAre("x", "..."));
}

TEST(DirentsTest, AnEmptyBufferHasNoNames) {
  EXPECT_THAT(Names({}), IsEmpty());
}

TEST(DirentsTest, ARecordTooShortForItsHeadEndsTheWalk) {
  std::vector<char> buffer;
  Append(buffer, "first");
  Append(buffer, "second", kNameAt);
  Append(buffer, "third");
  EXPECT_THAT(Names(buffer), ElementsAre("first"));
}

TEST(DirentsTest, ARecordPastTheEndOfTheBufferEndsTheWalk) {
  std::vector<char> buffer;
  Append(buffer, "first");
  Append(buffer, "second");
  buffer.resize(buffer.size() - kAlign);
  EXPECT_THAT(Names(buffer), ElementsAre("first"));
}

}  // namespace
}  // namespace dcfs
