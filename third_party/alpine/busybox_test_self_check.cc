// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of busybox_test: the applet check over a list that
// lacks an applet. With `find` missing from the list the check must fail with
// its "missing required applets" message; with the list it itself requires, it
// must pass.
#include <string>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/str_join.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/alpine/busybox_check.h"

namespace dcfs::busybox {
namespace {

using ::testing::Gt;
using ::testing::IsEmpty;

constexpr size_t kLeastRequired = 50;

// The applets the check requires, without `find`.
std::vector<std::string> WithoutFind() {
  std::vector<std::string> applets = RequiredApplets();
  std::erase(applets, "find");
  return applets;
}

TEST(BusyboxCheckTest, TheRequiredListIsReadAndHasFind) {
  EXPECT_THAT(RequiredApplets().size(), Gt(kLeastRequired));
  EXPECT_EQ(WithoutFind().size(), RequiredApplets().size() - 1)
      << "find is not a required applet any more; pick another one";
}

TEST(BusyboxCheckTest, AListWithoutFindIsRejectedNamingIt) {
  EXPECT_EQ(MissingAppletsMessage(absl::StrJoin(WithoutFind(), "\n")),
            "busybox --list is missing required applets: find");
}

TEST(BusyboxCheckTest, TheFullListIsAccepted) {
  EXPECT_THAT(MissingAppletsMessage(absl::StrJoin(RequiredApplets(), "\n")),
              IsEmpty());
}

}  // namespace
}  // namespace dcfs::busybox
