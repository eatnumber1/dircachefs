// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a handle may open after a crash or a power cut.
#include "test/qemu/guest/held_handles.h"

#include <asm-generic/errno.h>
#include <sys/stat.h>

#include <cerrno>
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;

constexpr ObjectIdentity kServed = {.ino = 11, .type = S_IFREG};
constexpr ObjectIdentity kBacking = {.ino = 51, .type = S_IFREG};

absl::Status Fails(int error) { return ErrnoToStatus(error, "open"); }

std::string Problem(const absl::StatusOr<ObjectIdentity> &served_now,
                    const absl::StatusOr<ObjectIdentity> &backing_now) {
  return HandleProblem({.path = "/t/a",
                        .served = {.handle = {}, .object = kServed},
                        .backing = {.handle = {}, .object = kBacking}},
                       served_now, backing_now);
}

TEST(HandleProblemTest, TheSameObjectIsRight) {
  EXPECT_EQ(Problem(kServed, kBacking), "");
}

TEST(HandleProblemTest, AStaleHandleIsRight) {
  EXPECT_EQ(Problem(Fails(ESTALE), Fails(ESTALE)), "");
  EXPECT_EQ(Problem(Fails(ESTALE), kBacking), "");
}

TEST(HandleProblemTest, AnotherErrorIsWrong) {
  EXPECT_THAT(Problem(Fails(ENOENT), kBacking), HasSubstr("ENOENT"));
  EXPECT_THAT(Problem(Fails(EIO), Fails(ESTALE)), HasSubstr("EIO"));
}

TEST(HandleProblemTest, AnotherObjectIsWrong) {
  EXPECT_EQ(Problem(ObjectIdentity{.ino = 99, .type = S_IFREG}, kBacking),
            "the handle of /t/a opened inode 99, was 11");
  EXPECT_THAT(
      Problem(ObjectIdentity{.ino = kServed.ino, .type = S_IFDIR}, kBacking),
      HasSubstr("another type"));
}

// dcfs must not answer for an object that the backing filesystem lost, nor for
// one whose inode number has a new object.
TEST(HandleProblemTest, AnObjectThatIsGoneIsWrong) {
  EXPECT_THAT(Problem(kServed, Fails(ESTALE)), HasSubstr("gone"));
  EXPECT_THAT(Problem(kServed, ObjectIdentity{.ino = 77, .type = S_IFREG}),
              HasSubstr("gone"));
  EXPECT_THAT(
      Problem(kServed, ObjectIdentity{.ino = kBacking.ino, .type = S_IFDIR}),
      HasSubstr("gone"));
}

}  // namespace
}  // namespace dcfs
