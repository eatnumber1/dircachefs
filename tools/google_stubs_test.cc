// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/google_stubs.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "groundrules/rule_file.h"
#include "gtest/gtest.h"
#include "tools/rules_gen.h"
#include "tools/testonly/pinned_guides_fixture.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

constexpr std::string_view kTable =
    "# source <TAB> audience <TAB> strength\n"
    "cpp#Background\tauthor\tguidance\n"
    "cpp#Self_contained_Headers\tauthor,style-review\trule\n"
    "cpp#Naming\tauthor,style-review\trule\n"
    "python#s2-lang\tauthor,style-review\trule\n"
    "python#s2.1-lint\tauthor,style-review,correctness\trule\n"
    "python#s2.2-imports\tauthor,style-review\trule\n"
    "shell#s1-background\tauthor\tguidance\n"
    "shell#s1.1-which-shell\tauthor,style-review\trule\n";
constexpr std::string_view kNamingRow = "cpp#Naming\tauthor,style-review\trule";

FileTexts Guides() {
  return {{"cppguide.html", std::string(kFixtureCppGuide)},
          {"pyguide.md", std::string(kFixturePythonGuide)},
          {"shellguide.md", std::string(kFixtureShellGuide)}};
}

// The table with `row` in place of the one of the section Naming.
std::string TableWith(std::string_view row) {
  return absl::StrReplaceAll(kTable, {{kNamingRow, row}});
}

std::string StubPath(std::string_view name) {
  return absl::StrCat("docs/rules/google/", name, ".md");
}

TEST(GoogleStubsTest, EachSectionHasAStub) {
  GoogleStubs made = MakeGoogleStubs(Guides(), kTable);
  EXPECT_THAT(made.problems, IsEmpty());
  std::vector<std::string> paths;
  for (const auto &[path, text] : made.stubs) paths.push_back(path);
  EXPECT_THAT(
      paths,
      ElementsAre(StubPath("cpp-background"), StubPath("cpp-naming"),
                  StubPath("cpp-self-contained-headers"),
                  StubPath("python-2-1-lint"), StubPath("python-2-2-imports"),
                  StubPath("python-2-python-language-rules"),
                  StubPath("shell-background"),
                  StubPath("shell-which-shell-to-use")));
}

TEST(GoogleStubsTest, AStubIsATitleAndALink) {
  // Its order is its section's place in the guide.
  EXPECT_EQ(MakeGoogleStubs(Guides(), kTable)
                .stubs[StubPath("cpp-self-contained-headers")],
            R"(---
id: rule-cpp-self-contained-headers
kind: law
source: cpp#Self_contained_Headers
mechanized: none
audience: [author, style-review]
strength: rule
section: cpp
order: 2
title: Self-contained & Headers
---

Google C++ Style Guide, [Self-contained & Headers][guide].

[guide]: https://google.github.io/styleguide/cppguide.html#Self_contained_Headers

Read the pinned copy with:

```bash
tools/bazel run //tools:google_section -- cpp#Self_contained_Headers
```
)");
}

TEST(GoogleStubsTest, EachGuideHasItsPageAndItsStrengths) {
  FileTexts stubs = MakeGoogleStubs(Guides(), kTable).stubs;
  EXPECT_THAT(
      stubs[StubPath("python-2-1-lint")],
      AllOf(HasSubstr("styleguide/pyguide.html#s2.1-lint\n"),
            HasSubstr("\naudience: [author, style-review, correctness]\n")));
  EXPECT_THAT(stubs[StubPath("shell-background")],
              AllOf(HasSubstr("styleguide/shellguide.html#s1-background\n"),
                    HasSubstr("\nstrength: guidance\n")));
}

TEST(GoogleStubsTest, ASectionWithNoRowHasNoAudience) {
  EXPECT_THAT(
      MakeGoogleStubs(Guides(), TableWith("")).stubs[StubPath("cpp-naming")],
      HasSubstr("\naudience: []\nstrength: rule\n"));
}

TEST(GoogleStubsTest, TheChecksOfARowAreMechanized) {
  EXPECT_THAT(
      MakeGoogleStubs(Guides(), TableWith("cpp#Naming\tauthor\trule\t//t:a"))
          .stubs[StubPath("cpp-naming")],
      HasSubstr("\nmechanized: //t:a\n"));
  EXPECT_THAT(
      MakeGoogleStubs(Guides(),
                      TableWith("cpp#Naming\tauthor\trule\trepo_shape:b,//t:a"))
          .stubs[StubPath("cpp-naming")],
      HasSubstr("\nmechanized: [repo_shape:b, //t:a]\n"));
}

TEST(GoogleStubsTest, ABadRowIsAProblem) {
  struct Case {
    std::string_view row;
    std::string_view problem;
  };
  for (const Case &c : std::vector<Case>{
           {.row = "cpp#Naming\tauthor", .problem = "is not source, audience"},
           {.row = "cpp#Naming\tteacher\trule",
            .problem = "audience teacher is not one of author, "},
           {.row = "cpp#Naming\t\trule", .problem = "audience is empty"},
           {.row = "cpp#Naming\tauthor\tfirm",
            .problem = "strength firm is not one of rule, guidance"},
           {.row = "cpp#Naming\tauthor\trule\t",
            .problem = "mechanized checks  has an empty name"},
           {.row = "cpp#Naming\tauthor\trule\t//t:a,,//t:b",
            .problem = "mechanized checks //t:a,,//t:b has an empty name"},
           {.row = "cpp#Background\tauthor\trule",
            .problem = "cpp#Background is listed twice"}}) {
    std::vector<std::string> problems =
        MakeGoogleStubs(Guides(), TableWith(c.row)).problems;
    EXPECT_THAT(problems, ElementsAre(HasSubstr(absl::StrCat(
                              "audience.tsv: line 4: ", c.problem))));
  }
  EXPECT_THAT(
      MakeGoogleStubs(Guides(), TableWith("cpp#Gone\tauthor\trule")).problems,
      ElementsAre(HasSubstr("audience.tsv: names cpp#Gone, which is not a")));
}

TEST(GoogleStubsTest, TwoSectionsWithOneFileNameAreAProblem) {
  FileTexts guides = Guides();
  guides["cppguide.html"] = R"(<h2 id="Foo_Bar">A</h2><h2 id="Foo-Bar">B</h2>)";
  EXPECT_THAT(MakeGoogleStubs(guides, "").problems,
              ElementsAre(HasSubstr(
                  "cpp-foo-bar.md: is the file of cpp#Foo_Bar and cpp#Foo-Ba"
                  "r;")));
}

TEST(GoogleStubsTest, AGuideThatIsMissingIsAProblem) {
  FileTexts guides = Guides();
  guides.erase("pyguide.md");
  EXPECT_THAT(MakeGoogleStubs(guides, "").problems,
              ElementsAre("pyguide.md: is missing"));
}

TEST(GoogleStubsTest, OnlyALinkOrACommandIsLongerThan80Columns) {
  FileTexts guides = Guides();
  guides["cppguide.html"] =
      "<h2 id=\"A_section_with_a_very_long_anchor_that_the_live_guide_links_to"
      "_by_name\">A very long title that wraps the sentence of its stub over "
      "two lines</h2>";
  FileTexts stubs = MakeGoogleStubs(guides, "").stubs;
  ASSERT_OK_AND_ASSIGN(RuleFile stub, ParseRuleFile(stubs.begin()->second));
  constexpr size_t kColumns = 80;
  int links = 0;
  for (std::string_view line : absl::StrSplit(stub.body, '\n')) {
    if (line.starts_with("tools/bazel run")) continue;
    if (line.starts_with("[guide]: ")) {
      ++links;
    } else {
      EXPECT_LE(line.size(), kColumns) << line;
    }
  }
  EXPECT_EQ(links, 1);
}

TEST(GoogleStubsTest, AMarkdownStubIsNamedForItsTitle) {
  // As upstream has them: the anchor of one section on another.
  FileTexts guides = Guides();
  guides["pyguide.md"] =
      "<a id=\"s3.17-main\"></a>\n\n### 3.16.5 Mathematical Notation\n\n"
      "<a id=\"main\"></a>\n\n### 3.17 Main\n";
  FileTexts stubs = MakeGoogleStubs(guides, "").stubs;
  EXPECT_THAT(stubs[StubPath("python-3-16-5-mathematical-notation")],
              HasSubstr("\nsource: python#s3.17-main\n"));
  EXPECT_THAT(stubs[StubPath("python-3-17-main")],
              HasSubstr("\nsource: python#main\n"));
}

TEST(GoogleStubsTest, TheStubsAreRules) {
  FileTexts files = MakeGoogleStubs(Guides(), kTable).stubs;
  files["docs/rules/google/_sections.md"] =
      "# Google\n\n## C++\n\n<!-- rules: cpp -->\n\n"
      "## Python\n\n<!-- rules: python -->\n\n"
      "## Shell\n\n<!-- rules: shell -->\n";
  RulesRead read = ReadRules(files);
  EXPECT_THAT(read.problems, IsEmpty());
  EXPECT_THAT(read.rules, SizeIs(8));
  FileTexts pages = RulePages(files);
  EXPECT_THAT(
      pages["docs/rules/reviewer-correctness.md"],
      AllOf(HasSubstr("## Python\n\n"
                      "- [2.1 Lint](/docs/rules/google/python-2-1-lint.md)\n"),
            Not(HasSubstr("Naming"))));
  EXPECT_THAT(pages["docs/rules/authors-guide.md"],
              HasSubstr("[Background](/docs/rules/google/cpp-background.md)"
                        " (guidance)"));
}

// `pages`, each as `PATH: REASON`, with ` (orphan)` after it for one that has
// to go.
std::vector<std::string> Described(const std::vector<StalePage> &pages) {
  std::vector<std::string> all;
  all.reserve(pages.size());
  for (const StalePage &page : pages) {
    all.push_back(absl::StrCat(page.path, ": ", page.reason,
                               page.orphan ? " (orphan)" : ""));
  }
  return all;
}

TEST(GoogleStubsTest, AStubThatIsNotAsMadeIsStale) {
  FileTexts stubs = MakeGoogleStubs(Guides(), kTable).stubs;
  FileTexts files = stubs;
  files["docs/rules/google/_sections.md"] = "";
  files["docs/rules/style/other.md"] = "";
  EXPECT_THAT(StaleGoogleStubs(stubs, files), IsEmpty());

  files[StubPath("cpp-naming")] = "edited\n";
  files.erase(StubPath("shell-background"));
  files[StubPath("cpp-gone")] = "";
  EXPECT_THAT(
      Described(StaleGoogleStubs(stubs, files)),
      ElementsAre("docs/rules/google/cpp-naming.md: is stale",
                  "docs/rules/google/shell-background.md: is missing",
                  "docs/rules/google/cpp-gone.md: is for no section of the "
                  "pinned copy (orphan)"));
}

}  // namespace
}  // namespace dcfs
