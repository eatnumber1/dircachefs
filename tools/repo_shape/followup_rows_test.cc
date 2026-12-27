// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/followup_rows.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Key;
using ::testing::SizeIs;
using ::testing::StartsWith;

struct Fields {
  std::string_view id = "F1";
  std::string_view date = "2026-10-23";
  std::string_view owner = "Product";
  std::string_view trigger = "now";
  std::string_view status = "open";
};

std::string Row(const Fields &fields) {
  return absl::StrCat(
      absl::StrJoin({fields.id, fields.date, fields.owner, fields.trigger,
                     std::string_view("a text"), fields.status},
                    "\t"),
      "\n");
}

// The defects of the files `files` of the directory, each with its file's name.
std::vector<std::string> Defects(const SourceTree::Files &files) {
  SourceTree::Files tree;
  for (const auto &[name, text] : files) {
    tree[absl::StrCat("docs/plan/followups/", name)] = text;
  }
  std::vector<std::string> defects;
  for (const FollowupDefect &defect : ReadFollowups(SourceTree(tree)).defects) {
    defects.push_back(absl::StrCat(BaseName(defect.path), ": ", defect.what));
  }
  return defects;
}

std::vector<std::string> DefectsOf(const Fields &fields) {
  return Defects({{"F1.tsv", Row(fields)}});
}

TEST(ReadFollowups, ReadsEachRow) {
  Followups followups = ReadFollowups(
      SourceTree({{"docs/plan/followups/F10.tsv",
                   Row({.id = "F10", .trigger = "merged:25.71"})},
                  {"docs/plan/followups/F9.tsv", Row({.id = "F9"})},
                  {"docs/plan/followups/README.md", "a\nb\n"},
                  {"docs/plan/followups/BUILD.bazel", ""},
                  {"docs/plan/F1.tsv", "no row\n"}}));
  EXPECT_THAT(followups.defects, IsEmpty());
  EXPECT_THAT(followups.rows, ElementsAre(Key("F10"), Key("F9")));
  const FollowupRow &row = followups.rows["F10"];
  EXPECT_EQ(row.date, "2026-10-23");
  EXPECT_EQ(row.owner, "Product");
  EXPECT_EQ(row.trigger, "merged:25.71");
  EXPECT_EQ(row.status, "open");
}

TEST(ReadFollowups, TakesFreeTextAndANoteForATrigger) {
  for (std::string_view trigger :
       {"next brief", "25.71 fact-check merged", "after merged:soon",
        "Max week resets (Fri 10-30 01:00) or 25.118 merges",
        "merged:25.27 (the benchmark note lands)", "merged:7", "merged:7.6a",
        "closed:F1 (another row)", "date:2026-11-07 (a cron)"}) {
    EXPECT_THAT(DefectsOf({.trigger = trigger}), IsEmpty()) << trigger;
  }
}

TEST(ReadFollowups, RefusesATriggerThatIsAlmostAForm) {
  for (std::string_view trigger :
       {"merged:", "merged:25.71 and 25.72", "merged:soon",
        "closed:", "closed:25.71", "date:", "date:tomorrow", "date:2026-02-30",
        "date:2026-13-01", "date:2026-11-07 on the dot"}) {
    EXPECT_THAT(DefectsOf({.trigger = trigger}),
                ElementsAre(StartsWith(
                    absl::StrCat("F1.tsv: has the trigger `", trigger, "`"))));
  }
}

TEST(ReadFollowups, WantsClosedToNameARow) {
  EXPECT_THAT(Defects({{"F1.tsv", Row({.trigger = "closed:F2"})},
                       {"F2.tsv", Row({.id = "F2", .status = "done"})}}),
              IsEmpty());
  EXPECT_THAT(DefectsOf({.trigger = "closed:F9"}),
              ElementsAre("F1.tsv: has the trigger `closed:F9`, which names no "
                          "row"));
}

TEST(ReadFollowups, WantsADayThatExists) {
  for (std::string_view date : {"", "2026-13-45", "2026-02-29", "20261023"}) {
    EXPECT_THAT(DefectsOf({.date = date}), ElementsAre(HasSubstr("the date")))
        << date;
  }
}

TEST(ReadFollowups, WantsAnOwnerWhoExistsForAnOpenRow) {
  for (std::string_view owner :
       {"Integration", "Product", "Mechanization", "russ"}) {
    EXPECT_THAT(DefectsOf({.owner = owner}), IsEmpty()) << owner;
  }
  for (std::string_view owner :
       {"Main", "Product, Mechanization", "product", "Product "}) {
    for (std::string_view status : {"", "open", "open; half done"}) {
      EXPECT_THAT(DefectsOf({.owner = owner, .status = status}),
                  ElementsAre(HasSubstr(
                      absl::StrCat("its owner is `", owner,
                                   "`, not one of Integration, Product, "
                                   "Mechanization, russ"))));
    }
  }
  EXPECT_THAT(DefectsOf({.owner = "Main", .status = "done"}), IsEmpty());
  EXPECT_THAT(DefectsOf({.owner = "", .status = "done"}),
              ElementsAre("F1.tsv: has no owner"));
}

TEST(ReadFollowups, SaysEachDefectOfARow) {
  EXPECT_THAT(DefectsOf({.date = "x", .owner = "Main", .trigger = "merged:"}),
              SizeIs(3));
}

TEST(ReadFollowups, WantsSixFields) {
  EXPECT_THAT(Defects({{"F1.tsv", "F1\t2026-10-23\towner\tnow\tdone\n"},
                       {"F2.tsv", "F2\t\t\t\t\t\t\n"}}),
              ElementsAre("F1.tsv: has 5 fields, not 6",
                          "F2.tsv: has 7 fields, not 6"));
}

TEST(ReadFollowups, WantsTheIdForTheName) {
  EXPECT_THAT(Defects({{"F2.tsv", Row({.id = "F3"})}}),
              ElementsAre(StartsWith("F2.tsv: holds the row `F3`")));
  for (std::string_view name : {"notes.txt", "G1.tsv", "F.tsv", "F1"}) {
    EXPECT_THAT(Defects({{std::string(name), Row({})}}),
                ElementsAre(HasSubstr(": is no row")))
        << name;
  }
}

TEST(ReadFollowups, WantsOneLineOfText) {
  for (std::string_view text : {"", "\n\n", "F1\tx\nF1\ty\n", "F1\tx\ntail"}) {
    EXPECT_THAT(
        Defects({{"F1.tsv", std::string(text)}}),
        ElementsAre("F1.tsv: does not hold one line that ends in a newline"))
        << text;
  }
  EXPECT_THAT(Defects({{"F1.tsv", "F1\t\xff\n"}}),
              ElementsAre(HasSubstr(": is no row")));
}

TEST(IsOpenStatus, ReadsTheFirstWord) {
  for (std::string_view status : {"", "open", "Open (waiting)", " open", "-"}) {
    EXPECT_TRUE(IsOpenStatus(status)) << status;
  }
  for (std::string_view status : {"done", "opened", "deleted (open)"}) {
    EXPECT_FALSE(IsOpenStatus(status)) << status;
  }
}

}  // namespace
}  // namespace dcfs
