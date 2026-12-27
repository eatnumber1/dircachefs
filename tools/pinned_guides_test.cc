// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/pinned_guides.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/testonly/pinned_guides_fixture.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsNull;
using ::testing::Not;
using ::testing::Optional;
using ::testing::StartsWith;

const PinnedGuide &Cpp() { return kPinnedGuides[0]; }
const PinnedGuide &Python() { return kPinnedGuides[1]; }
const PinnedGuide &Shell() { return kPinnedGuides[2]; }

// The sections of `guide`, each as `ANCHOR: TITLE`.
std::vector<std::string> Sections(const PinnedGuide &guide,
                                  std::string_view text) {
  std::vector<std::string> sections;
  for (const GuideSection &section : GuideSections(guide, text)) {
    sections.push_back(absl::StrCat(section.anchor, ": ", section.title));
  }
  return sections;
}

TEST(PinnedGuidesTest, AGuideIsFoundByItsKey) {
  EXPECT_EQ(FindPinnedGuide("cpp"), &Cpp());
  EXPECT_EQ(FindPinnedGuide("python"), &Python());
  EXPECT_EQ(FindPinnedGuide("shell"), &Shell());
  EXPECT_THAT(FindPinnedGuide("cobol"), IsNull());
}

TEST(PinnedGuidesTest, CppSectionsAreTheHeadingsWithAnIdOfTheirOwn) {
  EXPECT_THAT(Sections(Cpp(), kFixtureCppGuide),
              ElementsAre("Background: Background",
                          "Self_contained_Headers: Self-contained & Headers",
                          "Naming: Naming"));
}

TEST(PinnedGuidesTest, TheTitleOfAGuideIsNoSection) {
  EXPECT_THAT(Sections(Cpp(), "<h1 id=\"T\">T</h1><h2 id=\"A\">A</h2>"),
              ElementsAre("A: A"));
}

TEST(PinnedGuidesTest, AnHtmlHeadingThatDoesNotCloseIsNone) {
  EXPECT_THAT(Sections(Cpp(), "<h2 id=\"A\">A<h3 id=\"B\">B</h3>"),
              ElementsAre("B: B"));
}

TEST(PinnedGuidesTest, MarkdownSectionsHaveTheFirstNumberedAnchor) {
  // Their parts, Definition and Decision, are none, nor is a line of code.
  EXPECT_THAT(Sections(Python(), kFixturePythonGuide),
              ElementsAre("s2-lang: 2 Python Language Rules",
                          "s2.1-lint: 2.1 Lint", "s2.2-imports: 2.2 Imports"));
  EXPECT_THAT(Sections(Shell(), kFixtureShellGuide),
              ElementsAre("s1-background: Background",
                          "s1.1-which-shell: Which Shell to Use"));
}

TEST(PinnedGuidesTest, TextBetweenAnAnchorAndAHeadingPartsThem) {
  EXPECT_THAT(Sections(Python(), "<a id=\"a\"></a>\ntext\n## A\n"), IsEmpty());
  EXPECT_THAT(Sections(Python(), "<a id=\"a\"></a>\n```\n```\n## A\n"),
              IsEmpty());
}

TEST(PinnedGuidesTest, AMarkdownTitleIsPlainText) {
  EXPECT_THAT(
      Sections(Python(), "<a id=\"a\"></a>\n## `a` \\_b\\_ and so on\u2026  "),
      ElementsAre("a: a _b_ and so on..."));
}

TEST(PinnedGuidesTest, AMarkdownSectionEndsAtTheNextHeadingOfItsLevel) {
  std::optional<std::string> text =
      GuideSectionText(Python(), kFixturePythonGuide, "s2.1-lint");
  // The anchors above the next heading are not in it.
  EXPECT_THAT(text,
              Optional(AllOf(StartsWith("### 2.1 [Lint](#lint)\n\nRun pylint."),
                             HasSubstr("What it is."),
                             EndsWith("```python\n# not a heading\n```\n"))));
  EXPECT_THAT(GuideSectionText(Python(), kFixturePythonGuide, "s2.2-imports"),
              Optional(std::string("### 2.2 Imports\n\nImports text.\n")));
}

TEST(PinnedGuidesTest, ACppSectionIsItsHtml) {
  EXPECT_THAT(
      GuideSectionText(Cpp(), kFixtureCppGuide, "Self_contained_Headers"),
      Optional(AllOf(StartsWith("<h3 id=\"Self_contained_Headers\">"),
                     HasSubstr("should be self-contained."),
                     EndsWith("<p>Decision text.</p>\n"))));
  EXPECT_THAT(GuideSectionText(Cpp(), kFixtureCppGuide, "Background"),
              Optional(AllOf(HasSubstr("Decision text."),
                             Not(HasSubstr("Naming text.")))));
}

TEST(PinnedGuidesTest, AnUnknownAnchorHasNoText) {
  EXPECT_EQ(GuideSectionText(Cpp(), kFixtureCppGuide, "No_Such_Section"),
            std::nullopt);
  // The first heading has no anchor.
  EXPECT_EQ(GuideSectionText(Cpp(), kFixtureCppGuide, ""), std::nullopt);
}

}  // namespace
}  // namespace dcfs
