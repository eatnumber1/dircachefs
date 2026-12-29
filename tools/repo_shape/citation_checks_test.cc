// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/citation_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "checks/source_tree.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

constexpr std::string_view kPinList = "tools/repo_shape_kernel_pins.txt";

// The list of the check, with no entry, and the files that `files` adds.
SourceTree Tree(SourceTree::Files files) {
  files.try_emplace(std::string(kPinList), "# known\n");
  return SourceTree(files);
}

constexpr std::string_view kFact =
    "// The kernel keeps it (fs/fuse/dir.c: fuse_do_setattr).\n";
constexpr std::string_view kRow =
    "dcfs/a.cc|fs/fuse/dir.c:fuse_do_setattr|other|1\n";

std::vector<std::string> Pins(const SourceTree::Files &files) {
  return TextsOfRealRules(KernelFactPins(Tree(files)));
}

std::string FactAnd(std::string_view rest) { return absl::StrCat(kFact, rest); }

TEST(KernelFactPins, RefusesACommentWithNeitherForm) {
  EXPECT_THAT(
      Pins({{"dcfs/a.cc", std::string(kFact)}}),
      ElementsAre(StartsWith(
          "dcfs/a.cc:1: cites fs/fuse/dir.c:fuse_do_setattr and has neither "
          "`Pinned: Suite.Case` nor `Read, not pinned: WHAT`; fix: keep the "
          "reference, and add")));
}

TEST(KernelFactPins, TakesEitherForm) {
  EXPECT_THAT(Pins({
                  {"dcfs/a.cc",
                   FactAnd("// Pinned: FuseKernelFactsTest.Setattr\n\nint x;\n"
                           "// A kernel fact (fs/stat.c: generic_fillattr).\n"
                           "// Read, not pinned: nothing rests on it\n")},
                  {"dcfs/b.sql",
                   "-- A kernel fact (fs/stat.c: generic_fillattr).\n"
                   "-- Read, not pinned: a rename that is not atomic\n"},
                  {"dcfs/c.cc",
                   "/* The kernel keeps it (fs/fuse/dir.c).\n"
                   "   Pinned: FuseKernelFactsTest.A */\n"},
                  {"dcfs/d.cc", FactAnd("// Pinned: FuseKernelFactsTest.A, "
                                        "FuseKernelFactsTest.B\n")},
              }),
              IsEmpty());
}

TEST(KernelFactPins, ReadsEachCommentApart) {
  std::string pinned = FactAnd("// Pinned: FuseKernelFactsTest.A\n");
  EXPECT_THAT(Pins({{"dcfs/a.cc", absl::StrCat(pinned, "int x;\n", pinned)}}),
              IsEmpty());
  EXPECT_THAT(
      Pins({{"dcfs/a.cc", absl::StrCat(pinned, "int x;  // no\n", kFact)}}),
      ElementsAre(StartsWith("dcfs/a.cc:4: cites")));
}

TEST(KernelFactPins, RefusesAnEmptyReasonWhateverTheListSays) {
  EXPECT_THAT(
      Pins({{std::string(kPinList), std::string(kRow)},
            {"dcfs/a.cc", FactAnd("// Read, not pinned:\n//\n")}}),
      ElementsAre(
          HasSubstr("has `Read, not pinned:` with nothing after it; fix: say "
                    "what goes wrong if the kernel changes, or `nothing rests "
                    "on it`; keep the reference"),
          HasSubstr("lists 1 more for dcfs/a.cc")));
}

TEST(KernelFactPins, WantsTheNamesOfThePinnedOnItsLine) {
  // //tools:kernel_pins_test reads the names of the one line, so a name on the
  // next would be checked nowhere.
  for (std::string_view pin :
       {"// Pinned:\n// FuseKernelFactsTest.A\n",
        "// Pinned: FuseKernelFactsTest.A,\n// FuseKernelFactsTest.B\n",
        "/* Pinned: FuseKernelFactsTest.A\n   FuseKernelFactsTest.B */\n"}) {
    EXPECT_THAT(Pins({{"dcfs/a.cc", FactAnd(pin)}}),
                ElementsAre(HasSubstr("names of `Pinned:` go on its one line")))
        << pin;
  }
}

TEST(KernelFactPins, AllowsWhatTheListCounts) {
  EXPECT_THAT(Pins({{std::string(kPinList), std::string(kRow)},
                    {"dcfs/a.cc", std::string(kFact)}}),
              IsEmpty());
  EXPECT_THAT(
      Pins({{std::string(kPinList), std::string(kRow)},
            {"dcfs/a.cc", "int x;\n"}}),
      ElementsAre(AllOf(
          HasSubstr("lists 1 more for dcfs/a.cc than it has comments without a "
                    "form of fs/fuse/dir.c:fuse_do_setattr"),
          HasSubstr("keep the reference where it helps a reader"))));
}

TEST(KernelFactPins, KnowsACommentThatMoved) {
  EXPECT_THAT(Pins({{std::string(kPinList), std::string(kRow)},
                    {"dcfs/a.cc", absl::StrCat("int x;\n\n\n", kFact)}}),
              IsEmpty());
  EXPECT_THAT(Pins({{std::string(kPinList), std::string(kRow)},
                    {"dcfs/b.cc", std::string(kFact)}}),
              IsEmpty());
}

TEST(KernelFactPins, KnowsACommentThatLostACitation) {
  EXPECT_THAT(Pins({{std::string(kPinList),
                     "dcfs/a.cc|fs/fuse/dir.c:fuse_do_setattr "
                     "fs/fuse/dir.c:create_new_link|other|1\n"},
                    {"dcfs/a.cc", std::string(kFact)}}),
              IsEmpty());
}

TEST(KernelFactPins, LeavesTheRowOfACommentWithMoreCitations) {
  EXPECT_THAT(Pins({{std::string(kPinList),
                     "dcfs/a.cc|fs/namei.c|other|1\n"
                     "dcfs/a.cc|fs/fuse/dir.c fs/namei.c|other|1\n"},
                    {"dcfs/a.cc",
                     "// A fact (fs/namei.c).\nint x;\n"
                     "// A fact (fs/fuse/dir.c and fs/namei.c).\n"}}),
              IsEmpty());
}

TEST(KernelFactPins, RefusesANewCommentBesideARemovedOne) {
  EXPECT_THAT(
      Pins({{std::string(kPinList), std::string(kRow)},
            {"dcfs/a.cc", "// Another fact (mm/filemap.c: filemap_fault).\n"}}),
      ElementsAre(HasSubstr("cites mm/filemap.c:filemap_fault"),
                  HasSubstr("lists 1 more for dcfs/a.cc")));
}

TEST(KernelFactPins, RefusesALineThatIsNoRow) {
  for (std::string_view row :
       {"dcfs/a.cc|fs/stat.c|1\n", "dcfs/a.cc|fs/stat.c|other|many\n"}) {
    EXPECT_THAT(Pins({{std::string(kPinList), std::string(row)}}),
                ElementsAre(HasSubstr("has a line that is no row")))
        << row;
  }
}

TEST(KernelFactPins, ReadsTheProductAlone) {
  std::string sql = "-- The kernel keeps it (fs/fuse/dir.c).\n";
  EXPECT_THAT(Pins({{"dcfs/a_test.cc", std::string(kFact)},
                    {"dcfs/testonly/b.cc", std::string(kFact)},
                    {"tools/c.cc", std::string(kFact)},
                    {"dcfs/released_schemas/schema_v22.sql", sql},
                    {"tools/carried_copies.txt",
                     "dcfs/up.h | unmodified | x | y | 0\n"},
                    {"dcfs/up.h", std::string(kFact)}}),
              IsEmpty());
  EXPECT_THAT(
      Pins({{"dcfs/schema.sql", absl::StrCat(sql, "SELECT 1;\n", sql)}}),
      SizeIs(2));
}

}  // namespace
}  // namespace dcfs
