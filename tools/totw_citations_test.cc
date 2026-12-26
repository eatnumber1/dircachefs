// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every Tip of the Week cited in docs/style.md, docs/abseil-utilities.md,
// docs/design.md and the C and C++ of the tree is a published tip: one the
// index of the pinned archive ($TIPS_INDEX, //third_party/abseil_tips) lists. A
// number cited from memory need not exist. The files checked are the test's
// declared data, found below its working directory.
//
// The invalid citations below are made by Cite, or this file would be a
// finding.
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

using Tips = absl::flat_hash_set<int>;

// The numbers of the tips an index lists: the first field of each line.
absl::StatusOr<Tips> PublishedTips(std::string_view index) {
  Tips tips;
  for (std::string_view line : absl::StrSplit(index, '\n', absl::SkipEmpty())) {
    int number = 0;
    if (!absl::SimpleAtoi(line.substr(0, line.find('\t')), &number)) {
      return InvalidArgumentErrorBuilder()
             << "not a line of an index: " << line;
    }
    tips.insert(number);
  }
  return tips;
}

// A line for each citation in `text`, the file at `path`, that is not of one of
// `published`.
std::vector<std::string> FindingsIn(std::string_view path,
                                    std::string_view text,
                                    const Tips &published) {
  static const absl::NoDestructor<RE2> kCitation(
      R"((?i)((?:\btotw\s*[#/]?\s*|\btips?\s+of\s+the\s+week\s*#?\s*|)"
      R"(\babseil\.io/tips/)(\d+))\b)");
  static const absl::NoDestructor<RE2> kMoreOfTheNumber(R"([.-]\d)");
  std::vector<std::string> findings;
  std::string_view rest = text;
  std::string_view citation;
  std::string_view digits;
  while (RE2::FindAndConsume(&rest, *kCitation, &citation, &digits)) {
    // A version or a date, not a tip.
    if (RE2::Consume(&rest, *kMoreOfTheNumber)) continue;
    int number = 0;
    if (absl::SimpleAtoi(digits, &number) && published.contains(number)) {
      continue;
    }
    std::string_view before =
        text.substr(0, static_cast<size_t>(citation.data() - text.data()));
    findings.push_back(absl::StrCat(
        path, ":", std::ranges::count(before, '\n') + 1, ": TotW ", digits,
        " is not a published tip; fix: cite a tip the index lists "
        "(//third_party/abseil_tips:index.tsv); see "
        "docs/rules/style/precedence-abseil-tips.md"));
  }
  return findings;
}

bool IsChecked(std::string_view path) {
  return path == "docs/style.md" || path == "docs/abseil-utilities.md" ||
         path == "docs/design.md" || path.ends_with(".cc") ||
         path.ends_with(".h") || path.ends_with(".c");
}

// The findings of the files below the directory `root`.
absl::StatusOr<std::vector<std::string>> FindingsBelow(std::string_view root,
                                                       const Tips &published) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(root));
  std::vector<std::string> findings;
  for (const std::string &path : paths) {
    std::string_view name = std::string_view(path).substr(root.size() + 1);
    if (!IsChecked(name)) continue;
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(path));
    std::vector<std::string> found = FindingsIn(name, text, published);
    findings.insert(findings.end(), found.begin(), found.end());
  }
  return findings;
}

std::string Cite(std::string_view number) {
  return absl::StrCat("TotW #", number);
}

std::string Finding(std::string_view place, std::string_view number) {
  return absl::StrCat(place, ": TotW ", number,
                      " is not a published tip; fix: cite a tip the index "
                      "lists (//third_party/abseil_tips:index.tsv); see "
                      "docs/rules/style/precedence-abseil-tips.md");
}

std::vector<std::string> Findings(std::string_view text) {
  constexpr int kPublished = 42;
  return FindingsIn("a", text, Tips{kPublished});
}

TEST(TotwCitationsTest, ATipThatDoesNotExistIsAFindingWithItsLine) {
  EXPECT_THAT(Findings(absl::StrCat("See ", Cite("9999"), " for why.\n")),
              ElementsAre(Finding("a:1", "9999")));
  EXPECT_THAT(
      Findings(absl::StrCat("int x;\n// per ", Cite("7"), " do this\n")),
      ElementsAre(Finding("a:2", "7")));
  // More than an int holds.
  EXPECT_THAT(Findings(Cite("99999999999")),
              ElementsAre(Finding("a:1", "99999999999")));
}

TEST(TotwCitationsTest, EveryFormIsRead) {
  for (std::string_view form :
       {"TotW #", "TotW ", "TOTW ", "totw/", "https://abseil.io/tips/",
        "Tip of the Week #", "tips of the week "}) {
    EXPECT_THAT(Findings(absl::StrCat(form, "42, ")), IsEmpty()) << form;
    EXPECT_THAT(Findings(absl::StrCat(form, "43, ")),
                ElementsAre(Finding("a:1", "43")))
        << form;
  }
}

TEST(TotwCitationsTest, ACitationMayBeWrappedAndALineMayHoldTwo) {
  EXPECT_THAT(Findings(absl::StrCat("See TotW\n#", "9999 for why.\n")),
              ElementsAre(Finding("a:1", "9999")));
  EXPECT_THAT(Findings(absl::StrCat(Cite("9998"), " and ", Cite("9999"))),
              ElementsAre(Finding("a:1", "9998"), Finding("a:1", "9999")));
}

TEST(TotwCitationsTest, OtherNumbersAreNoCitations) {
  EXPECT_THAT(Findings("third_party/abseil_tips/ 25.32, bare tips/9999 and "
                       "tips for 2026\n"),
              IsEmpty());
  EXPECT_THAT(Findings("TotW 25.32 and TotW 2026-12 are not citations\n"),
              IsEmpty());
  EXPECT_THAT(Findings(absl::StrCat("TotW 25.32, then ", Cite("9999"), ".\n")),
              ElementsAre(Finding("a:1", "9999")));
}

TEST(TotwCitationsTest, TheIndexGivesTheNumbers) {
  EXPECT_THAT(PublishedTips("1\tstring_view\t_posts/a.md\n"
                            "42\tFactories\t_posts/b.md\n"),
              IsOkAndHolds(UnorderedElementsAre(1, 42)));
  EXPECT_THAT(PublishedTips("Factories\t42\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(TotwCitationsTest, TheThreeDocumentsAndTheCodeAreChecked) {
  ASSERT_OK_AND_ASSIGN(std::string root, ScriptNewDirectory("tree"));
  for (std::string_view path :
       {"docs/style.md", "docs/design.md", "docs/abseil-utilities.md",
        "dcfs/a.cc", "dcfs/a.h", "test/a.c", "README.md", "docs/plan/log.md",
        "tools/a.py"}) {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(root, "/", path), Cite("9999")),
                IsOk());
  }
  EXPECT_THAT(FindingsBelow(root, {}),
              IsOkAndHolds(UnorderedElementsAre(
                  Finding("docs/style.md:1", "9999"),
                  Finding("docs/design.md:1", "9999"),
                  Finding("docs/abseil-utilities.md:1", "9999"),
                  Finding("dcfs/a.cc:1", "9999"), Finding("dcfs/a.h:1", "9999"),
                  Finding("test/a.c:1", "9999"))));
}

TEST(TotwCitationsTest, EveryTipTheTreeCitesIsPublished) {
  ASSERT_OK_AND_ASSIGN(std::string index,
                       ReadFileToString(RequiredVariable("TIPS_INDEX")));
  ASSERT_OK_AND_ASSIGN(Tips published, PublishedTips(index));
  // Without them nothing is checked.
  ASSERT_THAT(ReadFileToString("docs/style.md"), IsOkAndHolds(Not(IsEmpty())));
  ASSERT_THAT(ReadFileToString("tools/totw_citations_test.cc"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> findings,
                       FindingsBelow(".", published));
  EXPECT_THAT(findings, IsEmpty());
}

}  // namespace
}  // namespace dcfs
