// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/dirents.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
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

absl::StatusOr<std::vector<std::string>> Names(
    const std::vector<char> &buffer) {
  std::vector<std::string> names;
  RETURN_IF_ERROR(ForEachDirentName(
      buffer, [&](std::string_view name) { names.emplace_back(name); }));
  return names;
}

// Expects that a walk over `buffer` fails with dcfs's own EIO, and says of
// which call.
void ExpectRefused(const std::vector<char> &buffer) {
  absl::Status walked = Names(buffer).status();
  EXPECT_THAT(GetErrnoFromStatus(walked), IsOkAndHolds(EIO)) << walked;
  EXPECT_TRUE(ProducedByDcfs(walked)) << walked;
  EXPECT_THAT(walked, StatusIs(_, HasSubstr("getdents64: ")));
}

TEST(DirentsTest, VisitsEachNameInOrder) {
  std::vector<char> buffer;
  Append(buffer, "a");
  Append(buffer, "a_longer_name_that_pads");
  Append(buffer, "b");
  EXPECT_THAT(Names(buffer),
              IsOkAndHolds(ElementsAre("a", "a_longer_name_that_pads", "b")));
}

TEST(DirentsTest, LeavesOutDotAndDotDot) {
  std::vector<char> buffer;
  Append(buffer, ".");
  Append(buffer, "..");
  Append(buffer, "x");
  Append(buffer, "...");
  EXPECT_THAT(Names(buffer), IsOkAndHolds(ElementsAre("x", "...")));
}

TEST(DirentsTest, AnEmptyBufferHasNoNames) {
  EXPECT_THAT(Names({}), IsOkAndHolds(IsEmpty()));
}

TEST(DirentsTest, ARecordTooShortForItsHeadIsAnError) {
  std::vector<char> buffer;
  Append(buffer, "first");
  Append(buffer, "second", kNameAt);
  Append(buffer, "third");
  ExpectRefused(buffer);
}

TEST(DirentsTest, ARecordOfNoLengthIsAnError) {
  std::vector<char> buffer;
  Append(buffer, "first");
  Append(buffer, "second");
  Store(std::span<char>(buffer).subspan(kReclenAt), uint16_t{0});
  ExpectRefused(buffer);
}

TEST(DirentsTest, ARecordPastTheEndOfTheBufferIsAnError) {
  std::vector<char> buffer;
  Append(buffer, "first");
  Append(buffer, "second");
  buffer.resize(buffer.size() - kAlign);
  ExpectRefused(buffer);
}

TEST(DirentsTest, BytesLeftThatHoldNoHeadAreAnError) {
  std::vector<char> buffer;
  Append(buffer, "first");
  buffer.resize(buffer.size() + kNameAt);
  ExpectRefused(buffer);
}

TEST(DirentsTest, ANameWithoutItsNulIsAnError) {
  std::vector<char> buffer;
  constexpr std::string_view kName = "no_nul";
  Append(buffer, kName, kNameAt + kName.size());
  buffer.resize(kNameAt + kName.size());
  ExpectRefused(buffer);
}

}  // namespace
}  // namespace dcfs
