// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/testonly/assert_ok_and_assign.h"

#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

// A type gtest has no printer for.
struct Unprintable {
  int number = 0;
};

// Assigns `from` to `to` as a test body does; the failure returns from here.
void Assign(absl::StatusOr<Unprintable> from, Unprintable &to) {
  ASSERT_OK_AND_ASSIGN(to, std::move(from));
}

TEST(AssertOkAndAssignTest, AnOkValueIsAssigned) {
  constexpr int kNumber = 7;
  Unprintable to;
  Assign(Unprintable{.number = kNumber}, to);
  EXPECT_EQ(to.number, kNumber);
}

// The failure says what the status says, for a value gtest can only show as
// bytes too.
TEST(AssertOkAndAssignTest, AFailurePrintsTheStatusNotBytes) {
  testing::TestPartResultArray failures;
  {
    testing::ScopedFakeTestPartResultReporter reporter(
        testing::ScopedFakeTestPartResultReporter::
            INTERCEPT_ONLY_CURRENT_THREAD,
        &failures);
    Unprintable to;
    Assign(absl::NotFoundError("no such trace"), to);
  }
  ASSERT_EQ(failures.size(), 1);
  EXPECT_TRUE(failures.GetTestPartResult(0).fatally_failed());
  EXPECT_THAT(std::string(failures.GetTestPartResult(0).message()),
              AllOf(HasSubstr("NOT_FOUND: no such trace"),
                    Not(HasSubstr("byte object"))));
}

}  // namespace
}  // namespace dcfs
