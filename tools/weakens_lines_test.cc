// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a commit message says in its `Weakens:` lines (tools/weakens_lines.h).
#include "tools/weakens_lines.h"

#include <string>
#include <string_view>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

std::vector<std::string> Texts(std::string_view message) {
  std::vector<std::string> texts;
  for (const WeakensLine &line : WeakensLinesOf(message)) {
    texts.push_back(line.text);
  }
  return texts;
}

TEST(WeakensLinesOf, ReadsEveryLineOfTheFinalParagraph) {
  EXPECT_THAT(Texts("subject\n\nbody\n\nWeakens: a is gone\n"
                    "Weakens: so is b\nCo-Authored-By: N/A\n"),
              ElementsAre("a is gone", "so is b"));
}

TEST(WeakensLinesOf, JoinsTheWrappedLinesUnderOne) {
  std::vector<WeakensLine> lines = WeakensLinesOf(
      "s\n\nWeakens: none: the first\n and more\n\tand more\n"
      "Co-Authored-By: N/A\n");
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(lines[0].first, "none: the first");
  EXPECT_EQ(lines[0].text, "none: the first and more and more");
}

TEST(WeakensLinesOf, ALineOutsideTheFinalParagraphIsNotRead) {
  EXPECT_THAT(Texts("s\n\nWeakens: in the body\n\nCo-Authored-By: N/A\n"),
              IsEmpty());
  EXPECT_THAT(Texts("s\n\nWeakens: a reason\n\ntrailing prose\n"), IsEmpty());
}

TEST(WeakensLinesOf, TheNameIsReadAsWritten) {
  EXPECT_THAT(Texts("s\n\nweakens: a reason\nWEAKENS: another\n"), IsEmpty());
  EXPECT_THAT(Texts("s\n\n Weakens: indented\n"), IsEmpty());
}

TEST(WeakensLinesOf, TheTextMayStartOnTheLineBelow) {
  std::vector<WeakensLine> lines =
      WeakensLinesOf("s\n\nWeakens:\n  wrapped\n  twice\n");
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(lines[0].first, "wrapped");
  EXPECT_EQ(lines[0].text, "wrapped twice");
}

TEST(WeakensLinesOf, ABlankOrEmptyMessageHasNone) {
  EXPECT_THAT(Texts(""), IsEmpty());
  EXPECT_THAT(Texts("\n  \n\n"), IsEmpty());
}

}  // namespace
}  // namespace dcfs
