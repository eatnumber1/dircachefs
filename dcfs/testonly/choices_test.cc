// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/choices.h"

#include <cstddef>
#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;

TEST(ChoicesTest, ARunForEachAnswerToEachQuestion) {
  std::vector<std::string> runs;
  Choices choices;
  do {
    // The second question is asked only in some runs.
    if (choices.Of<char>({'a', 'b', 'c'}) != 'a') choices.Either();
    runs.push_back(choices.ToString());
  } while (choices.Next());
  EXPECT_THAT(runs, ElementsAre("0", "1 0", "1 1", "2 0", "2 1"));
}

TEST(ChoicesTest, ARunThatAsksNothingIsTheOnlyOne) {
  EXPECT_FALSE(Choices().Next());
}

TEST(ChoicesTest, AnotherQuestionAfterTheSameAnswersFails) {
  constexpr size_t kAnotherCount = 3;
  EXPECT_NONFATAL_FAILURE(
      {
        Choices choices;
        choices.Either();
        choices.Next();
        choices.Below(kAnotherCount);
      },
      "after the answers 1");
}

TEST(ChoicesTest, FewerQuestionsAfterTheSameAnswersFail) {
  EXPECT_NONFATAL_FAILURE(
      {
        Choices choices;
        choices.Either();
        choices.Either();
        choices.Next();
        choices.Either();
        choices.Next();
      },
      "after the answers 0 1");
}

}  // namespace
}  // namespace dcfs
