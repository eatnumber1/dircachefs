// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/handle_walks.h"

#include <fcntl.h>

#include <cstdint>
#include <optional>

#include "dcfs/protocol_events.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::Optional;

constexpr Ino kName = 5;
constexpr Ino kOtherName = 6;
constexpr Ino kChild = 20;
constexpr Ino kOtherChild = 21;

TEST(HandleWalksTest, OnlyAnOpenWithNoFlagsIsAWalk) {
  EXPECT_TRUE(HandleWalks::IsWalk(O_RDONLY));
  EXPECT_FALSE(HandleWalks::IsWalk(O_RDONLY | O_DIRECTORY));
  // glibc's O_LARGEFILE is 0 on a 64-bit machine; the kernel's is not.
  constexpr uint32_t kKernelsLargefile = 0100000;
  EXPECT_FALSE(HandleWalks::IsWalk(kKernelsLargefile));
}

TEST(HandleWalksTest, AListingEndsWithItsOpenFile) {
  constexpr HandleWalks::Handle kOpen = 3;
  HandleWalks walks;
  EXPECT_FALSE(walks.IsOpen(kOpen));
  walks.Opened(kOpen);
  EXPECT_TRUE(walks.IsOpen(kOpen));
  walks.Released(kOpen);
  EXPECT_FALSE(walks.IsOpen(kOpen));
}

TEST(HandleWalksTest, AListedChildIsFoundUntilItIsForgotten) {
  HandleWalks walks;
  walks.Listed(kName, "a", kChild);
  walks.Listed(kName, "link", kChild);
  walks.Listed(kName, "b", kOtherChild);
  EXPECT_THAT(walks.ChildAt(kName, "a"), Optional(kChild));
  EXPECT_THAT(walks.ChildAt(kName, "link"), Optional(kChild));
  EXPECT_EQ(walks.ChildAt(kOtherName, "a"), std::nullopt);
  EXPECT_EQ(walks.ChildAt(kName, "c"), std::nullopt);

  walks.Forgot(kChild);
  EXPECT_EQ(walks.ChildAt(kName, "a"), std::nullopt);
  EXPECT_EQ(walks.ChildAt(kName, "link"), std::nullopt);
  EXPECT_THAT(walks.ChildAt(kName, "b"), Optional(kOtherChild));
}

// Another object took the name: the one before it goes alone.
TEST(HandleWalksTest, ANameIsTheLastListedChilds) {
  HandleWalks walks;
  walks.Listed(kName, "a", kChild);
  walks.Listed(kName, "a", kOtherChild);
  walks.Forgot(kChild);
  EXPECT_THAT(walks.ChildAt(kName, "a"), Optional(kOtherChild));
}

}  // namespace
}  // namespace dcfs
