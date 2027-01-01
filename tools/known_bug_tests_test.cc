// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// formal/known_bug_tests.txt has a row for each known bug of the model, and
// each row says which code tests fail if the code made that mistake (or why
// there are none): the refusals of tools/known_bug_tests.h are seen here on
// small tables, then the real table is judged against the real tree. Reads
// //tools:test_graph, the tree's C++ sources and the follow-up rows from its
// runfiles.
#include "tools/known_bug_tests.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "groundrules/refusal_testonly.h"
#include "grows/grows.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// A test rule of the graph with its sources, as a genquery prints it.
std::string TestRule(std::string_view kind, std::string_view name,
                     std::string_view source = "", bool manual = false,
                     std::string_view generator = "",
                     std::string_view extra = "") {
  std::string srcs = generator.empty() ? ""
                                       : absl::StrCat(
                                             "<string name=\"generator_name\" "
                                             "value=\"",
                                             generator, "\"/>\n");
  srcs += manual ? "<list name=\"tags\">\n<string "
                   "value=\"manual\"/>\n</list>\n"
                 : "";
  if (!source.empty()) {
    srcs += absl::StrCat("<list name=\"srcs\">\n<label value=\"", source,
                         "\"/>\n</list>\n");
  }
  return absl::StrCat("<rule class=\"", kind, "\" name=\"", name, "\">\n", srcs,
                      extra, "</rule>\n");
}

constexpr std::string_view kParamSource = R"(
TEST_P(SlopeClassTest, IsBounded) {}
TEST_P(Other, Case) {}
TEST_P(Orphan, Case) {}
TEST(Plain, Case) {}
INSTANTIATE_TEST_SUITE_P(Classes, SlopeClassTest, Values(1, 2));
INSTANTIATE_TEST_SUITE_P(
    Wide, SlopeClassTest, Values(3));
INSTANTIATE_TEST_CASE_P(Legacy, Other, Values(1));
INSTANTIATE_TEST_SUITE_P(, Nameless, Values(1));
INSTANTIATE_TEST_SUITE_P(NoComma Nope);
INSTANTIATE_TEST_SUITE_P(Pfx, , Values(1));
)";

constexpr std::string_view kUnitSource =
    "TEST_F(DirCacheFSTest, ARelinkKeepsTheRow) {}\n"
    "TEST(DeadConnectionTest, NothingIsClosed) {}\n";

// The rule that makes a test's initramfs, with the guest args of the test as
// the text of /test/args.
std::string Initramfs(std::string_view test, std::string_view args) {
  return absl::StrCat(R"(<rule class="run_program" name=")", test,
                      R"(_initramfs">
<list name="arguments">
<string value="test/disk0=vdb:ext4"/>
<string value="test/args=)",
                      args, R"("/>
</list>
</rule>
)");
}

// The same, with a filter after the usual first word.
std::string FilteredInitramfs(std::string_view test, std::string_view filter) {
  return Initramfs(test, filter.empty() ? "--dcfs_wrappers=suite"
                                        : absl::StrCat("--dcfs_wrappers=suite "
                                                       "--gtest_filter=",
                                                       filter));
}

// The args of a UML guest, as uml_test_target makes them.
std::string UmlArgs(std::string_view label, bool e2e) {
  return absl::StrCat(
      "<list name=\"args\">\n<string value=\"--label\"/>\n"
      "<string value=\"",
      label,
      "\"/>\n<string value=\"--needs\"/>\n<string "
      "value=\"--provides\"/>\n",
      e2e ? "<string value=\"--e2e\"/>\n<string "
            "value=\"s.sh\"/>\n"
          : "",
      "</list>\n");
}

// The rule that makes the initramfs of a trace test: it packs the binary.
std::string TraceImage(std::string_view name, std::string_view out,
                       std::string_view binary, std::string_view args) {
  return absl::StrCat(R"(<rule class="run_program" name=")", name,
                      R"(">
<list name="outs">
<output value=")",
                      out, R"("/>
</list>
<list name="srcs">
<label value=")",
                      binary, R"("/>
</list>
<list name="arguments">
<string value="test/args=)",
                      args,
                      R"("/>
</list>
</rule>
)");
}

// The graph the cases share: a unit test with sources, a guest test with
// none, a library (no test) and a model test.
absl::btree_map<std::string, dcfs::GuestRule> Graph() {
  return dcfs::ReadGuestGraph(absl::StrCat(
      TestRule("cc_test", "//t:unit_test", "//t:unit_test.cc"),
      TestRule("_host_sh_test", "//t:guest_test",
               "@bedrock//test/qemu:run_qemu_of_a_test", false, "",
               "<list name=\"args\">\n<string "
               "value=\"--modules\"/>\n</list>\n"),
      TestRule("cc_library", "//t:lib", "//t:lib.cc"),
      TestRule("cc_test", "//t:nosrc_test", "//t:missing.cc"),
      TestRule("cc_test", "//t:hdr_test", "//t:unit_test.h"),
      TestRule("cc_test", "//t:nocases_test", "//t:nocases.cc"),
      TestRule("_host_sh_test", "//t:macro_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:macro_test_bin", "//t:macro.cc"),
      FilteredInitramfs("//t:macro_test", ""),
      TestRule("cc_test", "//t:uml_case_uml", "", false, "",
               UmlArgs("//t:uml_case_uml", false)),
      TestRule("cc_binary", "//t:uml_case_bin", "//t:macro.cc"),
      FilteredInitramfs("//t:uml_case", "-DeadConnectionTest.*"),
      TestRule("cc_test", "//t:uml_noimg_uml", "", false, "",
               UmlArgs("//t:uml_noimg_uml", false)),
      TestRule("cc_binary", "//t:uml_noimg_bin", "//t:macro.cc"),
      TestRule("_host_sh_test", "//t:unit_lost_test",
               "@bedrock//test/qemu:run_qemu_of_a_test", false, "",
               "<list name=\"args\">\n<string value=\"--modules\"/>\n"
               "<string value=\"--unit\"/>\n</list>\n"),
      TestRule("_host_sh_test", "//t:script_test", "//t:runner.sh"),
      TestRule("sh_test", "//t:plain_sh_test", "//t:plain.sh"),
      TestRule("_verdict_test", "//t:rename_proof_test", "//t:rename.txt"),
      TestRule("_verdict_test", "//t:rename_vacuity_accept_test",
               "//t:accept.txt"),
      TestRule("_host_sh_test", "//t:param_neg_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:param_neg_test_bin", "//t:param.cc"),
      FilteredInitramfs("//t:param_neg_test",
                        "-Classes/SlopeClassTest.*:Wide/SlopeClassTest.*"),
      TestRule("_host_sh_test", "//t:param_pos_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:param_pos_test_bin", "//t:param.cc"),
      FilteredInitramfs("//t:param_pos_test", "SlopeTest.*"),
      TestRule("_host_sh_test", "//t:param_other_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:param_other_test_bin", "//t:param.cc"),
      FilteredInitramfs("//t:param_other_test", "-Legacy/Other.Case/3"),
      TestRule("_host_sh_test", "//t:param_wild_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:param_wild_test_bin", "//t:param.cc"),
      FilteredInitramfs("//t:param_wild_test", "Wide/SlopeClassTest.*/*"),
      TestRule("_host_sh_test", "//t:param_mark_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:param_mark_test_bin", "//t:param.cc"),
      FilteredInitramfs("//t:param_mark_test",
                        "Wide/SlopeClassTest.IsBounded/?"),
      TestRule("_host_sh_test", "//t:param_one_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:param_one_test_bin", "//t:param.cc"),
      FilteredInitramfs("//t:param_one_test", "Wide/SlopeClassTest.*/3"),
      TestRule("_host_sh_test", "//t:disabled_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:disabled_test_bin", "//t:disabled.cc"),
      FilteredInitramfs("//t:disabled_test", "*"),
      TestRule("_host_sh_test", "//t:disabled_run_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:disabled_run_test_bin", "//t:disabled.cc"),
      FilteredInitramfs("//t:disabled_run_test",
                        "* --gtest_also_run_disabled_tests"),
      TestRule("cc_test", "//t:uml_e2e_uml", "", false, "",
               UmlArgs("//t:uml_e2e_uml", true)),
      TestRule("cc_test", "//t:uml_lost_uml", "", false, "",
               UmlArgs("//t:uml_lost_uml", false)),
      TestRule("_tla_trace_test", "//t:trace_unit_test", "", false, "",
               "<boolean name=\"unit\" value=\"true\"/>\n<label "
               "name=\"initramfs\" value=\"//t:trace.cpio\"/>\n"),
      TraceImage("//t:trace_img", "//t:trace.cpio", "//t:trace_bin",
                 "--dcfs_wrappers=scenario "
                 "--gtest_filter=DeadConnectionTest.NothingIsClosed"),
      TestRule("cc_binary", "//t:trace_bin", "//t:macro.cc"),
      TestRule("_tla_trace_test", "//t:trace_lost_test", "", false, "",
               "<boolean name=\"unit\" value=\"true\"/>\n<label "
               "name=\"initramfs\" value=\"//t:nowhere.cpio\"/>\n"),
      TestRule("_tla_trace_test", "//t:trace_script_test", "", false, "",
               "<label name=\"initramfs\" value=\"//t:script.cpio\"/>\n"),
      TestRule("_host_sh_test", "//t:badcmd_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:badcmd_test_bin", "//t:macro.cc"),
      "<rule class=\"run_program\" name=\"//t:badcmd_test_initramfs\">\n"
      "<list name=\"arguments\">\n<string value=\"--out\"/>\n</list>\n"
      "</rule>\n",
      TestRule("_host_sh_test", "//t:last_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:last_test_bin", "//t:macro.cc"),
      FilteredInitramfs("//t:last_test", "-Other.* --gtest_filter=Dead*"),
      TestRule("_host_sh_test", "//t:blank_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:blank_test_bin", "//t:macro.cc"),
      Initramfs("//t:blank_test", "--dcfs_wrappers=suite --gtest_filter="),
      TestRule("_host_sh_test", "//t:neg_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:neg_test_bin", "//t:macro.cc"),
      FilteredInitramfs("//t:neg_test",
                        "-DirCacheFSTest.ARelinkKeepsTheRow:Other.*"),
      TestRule("_host_sh_test", "//t:pos_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:pos_test_bin", "//t:macro.cc"),
      FilteredInitramfs("//t:pos_test", "DeadConnectionTest.*-X.Y"),
      TestRule("_host_sh_test", "//t:open_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:open_test_bin", "//t:macro.cc"),
      FilteredInitramfs("//t:open_test", ""),
      TestRule("cc_test", "//t:arg_test", "//t:unit_test.cc", false, "",
               "<list name=\"args\">\n<string "
               "value=\"--gtest_filter=-DeadConnectionTest.*\"/>"
               "\n</list>\n"),
      TestRule("_host_sh_test", "//t:empty_test", "//t:runner.sh"),
      TestRule("cc_binary", "//t:empty_test_bin", "//t:nocases.cc"),
      TestRule("_host_sh_test", "//t:made_test", "//t:runner.sh", false,
               "make"),
      TestRule("cc_binary", "//t:made_binary", "//t:macro.cc", false, "make"),
      FilteredInitramfs("//t:made_test", ""),
      TestRule("cc_test", "//t:manual_test", "//t:unit_test.cc",
               /*manual=*/true),
      TestRule("py_test", "//t:other_test", "//t:other.py")));
}

std::optional<std::string> Some(std::string_view text) {
  return std::string(text);
}

// The text of a file of the fixture by its key, or none.
std::optional<std::string> Find(
    const absl::btree_map<std::string, std::string> &files,
    const std::string &key) {
  auto found = files.find(key);
  return found == files.end() ? std::nullopt
                              : std::optional<std::string>(found->second);
}

std::vector<std::string> Judge(std::string_view table,
                               const absl::btree_set<std::string> &bugs,
                               std::string_view model_only = "") {
  absl::btree_map<std::string, dcfs::GuestRule> rules = Graph();
  absl::btree_map<std::string, std::string> sources = {
      {"//t:unit_test.cc", std::string(kUnitSource)},
      {"//t:lib.cc", std::string(kUnitSource)},
      {"//t:unit_test.h", std::string(kUnitSource)},
      {"//t:macro.cc", std::string(kUnitSource)},
      {"//t:runner.sh", std::string(kUnitSource)},
      {"//t:nocases.cc", "int main() {}\n"},
      {"//t:param.cc", std::string(kParamSource)},
      {"//t:plain.sh", "true\n"},
      {"//t:disabled.cc",
       "TEST(Off, DISABLED_Case) {}\nTEST(DISABLED_Suite, Case) {}\n"
       "TEST(Plain, Case) {}\n"}};
  absl::btree_map<std::string, std::string> row_files = {
      {"F1", "F1\td\tw\tt\topen\n"},
      {"F2", "F2\td\tw\tt\tclosed\n"},
      {"F4", "F4\td\tw\tt\t\n"},
      {"F5", "F5\td\tw\tt\tpending triage\n"}};
  return dcfs::TextsOfRealRules(dcfs::KnownBugTestsProblems(
      table, model_only, bugs, rules,
      [&sources](const std::string &label) { return Find(sources, label); },
      [&row_files](const std::string &row) { return Find(row_files, row); }));
}

// The text a refusal of formal/known_bug_tests.txt ends with.
constexpr std::string_view kSee = "; see formal/known_bug_tests.txt";

TEST(KnownBugTestsTest, TheNameOfAKnownBugIsItsTestsLabelWithoutTheAffixes) {
  EXPECT_EQ(dcfs::KnownBugName("//formal:known_bug_a_b_test"), "a_b");
  EXPECT_EQ(dcfs::KnownBugName("//formal:other_test"), "");
  EXPECT_EQ(dcfs::KnownBugName("//t:known_bug_a_test"), "");
  EXPECT_EQ(dcfs::KnownBugName("//formal:known_bug_a"), "");
}

TEST(KnownBugTestsTest, TheCasesOfASourceAreItsTestMacros) {
  EXPECT_THAT(dcfs::GtestCases(absl::StrCat(
                  kUnitSource,
                  "  TEST_P(Suite, Param) {}\n// TEST(No, "
                  "Comment) {}\nTEST(Two,\n     Lines) {}\nTEST(, X) {}\n"
                  "TEST(No Comma) {}\nTEST(Foo, ) {}\n"
                  "TEST(Has_Underscore, And_Another) {}\n"
                  "TEST(Last, One")),
              UnorderedElementsAre("DirCacheFSTest.ARelinkKeepsTheRow",
                                   "DeadConnectionTest.NothingIsClosed",
                                   "Suite.Param", "Two.Lines",
                                   "Has_Underscore.And_Another", "Last.One"));
}

TEST(KnownBugTestsTest, EveryKindOfRowPasses) {
  EXPECT_THAT(
      Judge("# header\n\n"
            "a | //t:unit_test DirCacheFSTest.ARelinkKeepsTheRow\n"
            "b | //t:unit_test DeadConnectionTest.NothingIsClosed | "
            "//t:guest_test\n"
            "d | limitation: F1\n"
            "unmapped: e\n"
            "f | //t:uml_e2e_uml\n"
            "g | //t:trace_script_test\n"
            "h | //t:trace_unit_test DeadConnectionTest.NothingIsClosed\n",
            {"a", "b", "c", "d", "e", "f", "g", "h"},
            "# header\nc | abstracts the kernel\n"),
      IsEmpty());
}

TEST(KnownBugTestsTest, ACaseOfASourceThatIsNotThereIsRefused) {
  EXPECT_THAT(Judge("a | //t:nosrc_test Suite.Case\nb | //t:other_test A.B\n",
                    {"a", "b"}),
              SizeIs(2));
}

TEST(KnownBugTestsTest, ABugWithNoRowIsRefused) {
  EXPECT_THAT(
      Judge("a | limitation: F1\n", {"a", "b"}),
      ElementsAre(absl::StrCat(
          "formal/known_bug_tests.txt has no row for the known bug b, and "
          "formal/known_bug_model_only.txt has no line for it; fix: add `b | "
          "//target Suite.Case` naming the test that fails if the code made "
          "that mistake, or `b | limitation: Fnnnn` naming the open row, or "
          "`b | planned: Fnnnn` naming the open row that brings its code, or "
          "the line `b | WHY` to formal/known_bug_model_only.txt if it has "
          "no code counterpart, or (only for an old bug that has no test "
          "yet, and only with a `Grows:` trailer) `unmapped: b`",
          kSee)));
}

constexpr std::string_view kSeeModelOnly =
    "; see formal/known_bug_model_only.txt";

TEST(KnownBugTestsTest, AModelOnlyClaimIsALineOfItsOwnList) {
  EXPECT_THAT(
      Judge("a | model-only: abstracts the kernel\n", {"a"}),
      ElementsAre(absl::StrCat(
          "formal/known_bug_tests.txt line 1 says `model-only:` for a, which "
          "this file does not take; fix: move it to "
          "formal/known_bug_model_only.txt as `a | WHY`, a new line of a "
          "list that only shrinks: it needs a `Grows:` trailer that a "
          "reader judges",
          kSee)));
}

TEST(KnownBugTestsTest, TheModelOnlyListIsJudgedLikeTheTable) {
  EXPECT_THAT(
      Judge("a | limitation: F1\n", {"a", "b", "c"},
            "# header\na | why\nb | \nnone | why\nc | why\nc | again\n"
            "bare\n"),
      ElementsAre(
          absl::StrCat("formal/known_bug_model_only.txt line 2 is for a, "
                       "which has a row in formal/known_bug_tests.txt or "
                       "another line here; fix: keep one: a bug is mapped "
                       "to tests, or limited, or model-only",
                       kSeeModelOnly),
          absl::StrCat("formal/known_bug_model_only.txt line 3 `b |` is not "
                       "of the form `BUG | WHY`; fix: say why b has no code "
                       "counterpart after a `|`",
                       kSeeModelOnly),
          absl::StrCat("formal/known_bug_model_only.txt line 4 is for none, "
                       "which is no known bug of the model; fix: delete the "
                       "line, or rename it to the known bug it is for",
                       kSeeModelOnly),
          absl::StrCat("formal/known_bug_model_only.txt line 6 is for c, "
                       "which has a row in formal/known_bug_tests.txt or "
                       "another line here; fix: keep one: a bug is mapped "
                       "to tests, or limited, or model-only",
                       kSeeModelOnly),
          absl::StrCat("formal/known_bug_model_only.txt line 7 `bare` is not "
                       "of the form `BUG | WHY`; fix: say why bare has no "
                       "code counterpart after a `|`",
                       kSeeModelOnly)));
}

TEST(KnownBugTestsTest, ATargetWithCasesIsNamedWithACase) {
  EXPECT_THAT(
      Judge("a | //t:unit_test\nb | //t:macro_test\n"
            "c | //t:macro_test DirCacheFSTest.ARelinkKeepsTheRow\n"
            "d | //t:macro_test X.Y\n",
            {"a", "b", "c", "d"}),
      ElementsAre(
          absl::StrCat("formal/known_bug_tests.txt line 1 names //t:unit_test "
                       "with no case, but it has 2 gtest cases, so naming it "
                       "alone claims that any of them fails; fix: name the "
                       "case that fails, `//t:unit_test Suite.Case`; a "
                       "target with no gtest cases (a guest shell test) is "
                       "named alone",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 2 names "
                       "//t:macro_test with no case, but it has 2 gtest "
                       "cases, so naming it alone claims that any of them "
                       "fails; fix: name the case that fails, "
                       "`//t:macro_test Suite.Case`; a target with no gtest "
                       "cases (a guest shell test) is named alone",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 4 names the case X.Y "
                       "of //t:macro_test, which is not a TEST, TEST_F or "
                       "TEST_P of its sources; fix: spell the case as "
                       "Suite.Case, as the source defines it",
                       kSee)));
}

TEST(KnownBugTestsTest, ATestThatYieldsNoCasesIsRefusedUnlessItIsAShellGuest) {
  std::string refusal = absl::StrCat(
      "formal/known_bug_tests.txt line 1 names //t:nocases_test, whose "
      "sources yield no gtest cases and which is neither a shell guest test "
      "nor "
      "a proof; "
      "fix: name a test target that defines TEST, TEST_F or TEST_P cases, or "
      "a guest shell test or a proof (NAME_proof_test) alone; a test whose "
      "binary the graph cannot find "
      "is refused",
      kSee);
  auto refused = [&refusal](std::string_view target) {
    return absl::StrReplaceAll(refusal, {{"//t:nocases_test", target}});
  };
  EXPECT_THAT(Judge("a | //t:nocases_test\n", {"a"}), ElementsAre(refusal));
  EXPECT_THAT(Judge("a | //t:nocases_test X.Y\n", {"a"}), ElementsAre(refusal));
  // Only a header has the cases: they are not the target's sources.
  EXPECT_THAT(Judge("a | //t:hdr_test\n", {"a"}),
              ElementsAre(refused("//t:hdr_test")));
  // A target of another kind with no cases is no shell guest: it is not
  // accepted by elimination.
  EXPECT_THAT(Judge("a | //t:other_test\n", {"a"}),
              ElementsAre(refused("//t:other_test")));
  // A test with a binary that yields none.
  EXPECT_THAT(Judge("a | //t:empty_test\n", {"a"}),
              ElementsAre(refused("//t:empty_test")));
  // A unit trace test and a UML unit guest whose binary the graph cannot
  // find.
  EXPECT_THAT(
      Judge("a | //t:trace_lost_test\nb | //t:uml_lost_uml\n", {"a", "b"}),
      ElementsAre(refused("//t:trace_lost_test"),
                  absl::StrReplaceAll(
                      refusal, {{"line 1", "line 2"},
                                {"//t:nocases_test", "//t:uml_lost_uml"}})));
  // A qemu_test that runs a unit binary the graph cannot find is no shell
  // guest; a guest of a script, a trace test of a script and a host shell
  // test, which by its kind has no gtest cases, are.
  EXPECT_THAT(Judge("a | //t:unit_lost_test\nb | //t:script_test\n"
                    "c | //t:guest_test\nd | //t:trace_script_test\n"
                    "e | //t:plain_sh_test\n",
                    {"a", "b", "c", "d", "e"}),
              ElementsAre(refused("//t:unit_lost_test")));
}

class KnownBugTestsRowTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(KnownBugTestsRowTest, IsAccepted) {
  EXPECT_THAT(Judge(GetParam().input, {"a"}), IsEmpty());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, KnownBugTestsRowTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{
            "TheBinaryOfAGeneratedTestIsOfItsGenerator",
            "a | //t:made_test DirCacheFSTest.ARelinkKeepsTheRow\n"},
        bedrock::NamedInput<std::string_view>{
            "TheBinaryOfAUmlTargetIsTheBases",
            "a | //t:uml_case_uml DirCacheFSTest.ARelinkKeepsTheRow\n"},
        bedrock::NamedInput<std::string_view>{"AGuestShellTestIsNamedAlone",
                                              "a | //t:guest_test\n"}),
    bedrock::CaseName());

TEST(KnownBugTestsTest, AFilteredOutCaseIsRefused) {
  std::string excluded =
      " which the test's --gtest_filter=%s excludes, so it never runs there; "
      "fix: name the target whose filter runs the case (its siblings in "
      "BUILD.bazel run the others), or change the filter";
  EXPECT_THAT(
      Judge("a | //t:neg_test DirCacheFSTest.ARelinkKeepsTheRow\n"
            "b | //t:neg_test DeadConnectionTest.NothingIsClosed\n"
            "c | //t:pos_test DirCacheFSTest.ARelinkKeepsTheRow\n"
            "d | //t:pos_test DeadConnectionTest.NothingIsClosed\n"
            "e | //t:open_test DirCacheFSTest.ARelinkKeepsTheRow\n"
            "f | //t:arg_test DeadConnectionTest.NothingIsClosed\n"
            "g | //t:arg_test DirCacheFSTest.ARelinkKeepsTheRow\n",
            {"a", "b", "c", "d", "e", "f", "g"}),
      ElementsAre(
          absl::StrCat(
              "formal/known_bug_tests.txt line 1 names the case "
              "DirCacheFSTest.ARelinkKeepsTheRow of //t:neg_test,",
              absl::StrReplaceAll(excluded, {{"%s",
                                              "-DirCacheFSTest.ARelinkKeepsThe"
                                              "Row:Other.*"}}),
              kSee),
          absl::StrCat("formal/known_bug_tests.txt line 3 names the case "
                       "DirCacheFSTest.ARelinkKeepsTheRow of //t:pos_test,",
                       absl::StrReplaceAll(
                           excluded, {{"%s", "DeadConnectionTest.*-X.Y"}}),
                       kSee),
          absl::StrCat(
              "formal/known_bug_tests.txt line 6 names the case "
              "DeadConnectionTest.NothingIsClosed of //t:arg_test,",
              absl::StrReplaceAll(excluded, {{"%s", "-DeadConnectionTest.*"}}),
              kSee)));
}

TEST(KnownBugTestsTest, GtestFiltersRunWhatGtestRuns) {
  EXPECT_FALSE(dcfs::GtestFilterRuns("", "A.B"));  // an empty filter: nothing
  EXPECT_TRUE(dcfs::GtestFilterRuns("*", "A.B"));
  EXPECT_TRUE(dcfs::GtestFilterRuns("A.*", "A.B"));
  EXPECT_FALSE(dcfs::GtestFilterRuns("A.*", "C.B"));
  EXPECT_TRUE(dcfs::GtestFilterRuns("A.?:C.B", "C.B"));
  EXPECT_FALSE(dcfs::GtestFilterRuns("A.?", "A.BC"));
  EXPECT_FALSE(dcfs::GtestFilterRuns("-A.*", "A.B"));
  EXPECT_TRUE(dcfs::GtestFilterRuns("-A.*:C.*", "D.B"));
  EXPECT_FALSE(dcfs::GtestFilterRuns("-A.*:C.*", "C.B"));
  EXPECT_FALSE(dcfs::GtestFilterRuns("A.*-A.X", "A.X"));
  EXPECT_TRUE(dcfs::GtestFilterRuns("A.*-A.X", "A.Y"));
  EXPECT_TRUE(dcfs::GtestFilterRuns("-", "A.B"));  // all, less nothing
  EXPECT_FALSE(dcfs::GtestFilterRuns("A.*-B.*-C.*", "C.X"));  // `-` in the rest
}

TEST(KnownBugTestsTest, ATargetsFilterIsTheLastOneOfItsGuestArgsOrArgs) {
  auto rules = Graph();
  EXPECT_THAT(dcfs::GtestFilterOf("//t:open_test", rules),
              IsOkAndHolds(std::optional<std::string>()));
  EXPECT_THAT(dcfs::GtestFilterOf("//t:unit_test", rules),
              IsOkAndHolds(std::optional<std::string>()));
  EXPECT_THAT(dcfs::GtestFilterOf("//t:pos_test", rules),
              IsOkAndHolds(Some("DeadConnectionTest.*-X.Y")));
  EXPECT_THAT(dcfs::GtestFilterOf("//t:last_test", rules),
              IsOkAndHolds(Some("Dead*")));
  EXPECT_THAT(dcfs::GtestFilterOf("//t:blank_test", rules),
              IsOkAndHolds(Some("")));
  EXPECT_THAT(dcfs::GtestFilterOf("//t:uml_case_uml", rules),
              IsOkAndHolds(Some("-DeadConnectionTest.*")));
  EXPECT_THAT(dcfs::GtestFilterOf("//t:trace_unit_test", rules),
              IsOkAndHolds(Some("DeadConnectionTest.NothingIsClosed")));
  EXPECT_THAT(dcfs::GtestFilterOf("//t:badcmd_test", rules),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("have no `test/args=` text")));
  EXPECT_THAT(dcfs::GtestFilterOf("//t:trace_lost_test", rules),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("no initramfs rule of //t:trace_lost_test")));
}

TEST(KnownBugTestsTest, ACaseOfAGeneratedBinaryIsJudgedByItsFilter) {
  std::string excluded =
      " which the test's --gtest_filter=%s excludes, so it never runs there; "
      "fix: name the target whose filter runs the case (its siblings in "
      "BUILD.bazel run the others), or change the filter";
  EXPECT_THAT(
      Judge("a | //t:uml_case_uml DeadConnectionTest.NothingIsClosed\n"
            "b | //t:uml_case_uml DirCacheFSTest.ARelinkKeepsTheRow\n"
            "c | //t:trace_unit_test DirCacheFSTest.ARelinkKeepsTheRow\n"
            "d | //t:last_test DirCacheFSTest.ARelinkKeepsTheRow\n"
            "e | //t:last_test DeadConnectionTest.NothingIsClosed\n"
            "f | //t:blank_test DeadConnectionTest.NothingIsClosed\n"
            "g | //t:badcmd_test DeadConnectionTest.NothingIsClosed\n"
            "h | //t:uml_noimg_uml DeadConnectionTest.NothingIsClosed\n",
            {"a", "b", "c", "d", "e", "f", "g", "h"}),
      ElementsAre(
          absl::StrCat(
              "formal/known_bug_tests.txt line 1 names the case "
              "DeadConnectionTest.NothingIsClosed of //t:uml_case_uml,",
              absl::StrReplaceAll(excluded, {{"%s", "-DeadConnectionTest.*"}}),
              kSee),
          absl::StrCat(
              "formal/known_bug_tests.txt line 3 names the case "
              "DirCacheFSTest.ARelinkKeepsTheRow of //t:trace_unit_test,",
              absl::StrReplaceAll(
                  excluded, {{"%s", "DeadConnectionTest.NothingIsClosed"}}),
              kSee),
          absl::StrCat("formal/known_bug_tests.txt line 4 names the case "
                       "DirCacheFSTest.ARelinkKeepsTheRow of //t:last_test,",
                       absl::StrReplaceAll(excluded, {{"%s", "Dead*"}}), kSee),
          absl::StrCat("formal/known_bug_tests.txt line 6 names the case "
                       "DeadConnectionTest.NothingIsClosed of //t:blank_test,",
                       absl::StrReplaceAll(excluded, {{"%s", ""}}), kSee),
          absl::StrCat(
              "formal/known_bug_tests.txt line 7 names the case "
              "DeadConnectionTest.NothingIsClosed of //t:badcmd_test, whose "
              "--gtest_filter cannot be read: INVALID_ARGUMENT: the arguments "
              "of //t:badcmd_test_initramfs have no `test/args=` text; "
              "fix: name a test whose filter the check reads "
              "(the args of a cc_test, or the guest args in its initramfs "
              "command), or teach tools/known_bug_tests.cc this shape",
              kSee),
          absl::StrCat(
              "formal/known_bug_tests.txt line 8 names the case "
              "DeadConnectionTest.NothingIsClosed of //t:uml_noimg_uml, whose "
              "--gtest_filter cannot be read: NOT_FOUND: no initramfs "
              "rule of //t:uml_noimg_uml in the graph; fix: name a test "
              "whose filter the check reads (the args of a cc_test, or the "
              "guest args in its initramfs command), or teach "
              "tools/known_bug_tests.cc this shape",
              kSee)));
}

TEST(KnownBugTestsTest, TheInstantiationsOfAParameterizedSuiteAreItsPrefixes) {
  dcfs::GtestSource scan = dcfs::ScanGtest(kParamSource);
  EXPECT_THAT(scan.cases,
              UnorderedElementsAre("SlopeClassTest.IsBounded", "Other.Case",
                                   "Orphan.Case", "Plain.Case"));
  EXPECT_THAT(scan.param_cases,
              UnorderedElementsAre("SlopeClassTest.IsBounded", "Other.Case",
                                   "Orphan.Case"));
  EXPECT_THAT(scan.prefixes.at("SlopeClassTest"),
              UnorderedElementsAre("Classes", "Wide"));
  EXPECT_THAT(scan.prefixes.at("Other"), UnorderedElementsAre("Legacy"));
  EXPECT_EQ(scan.prefixes.count("Orphan"), 0u);
  EXPECT_THAT(scan.prefixes,
              testing::UnorderedElementsAre(testing::Key("SlopeClassTest"),
                                            testing::Key("Other")));
  EXPECT_THAT(dcfs::GtestCases(kParamSource), scan.cases);
}

TEST(KnownBugTestsTest, AParameterizedCaseIsJudgedByItsInstances) {
  std::string excluded =
      " which the test's --gtest_filter=%s excludes, so it never runs there; "
      "fix: name the target whose filter runs the case (its siblings in "
      "BUILD.bazel run the others), or change the filter";
  auto line = [&excluded](int number, std::string_view name,
                          std::string_view target, std::string_view filter) {
    return absl::StrCat("formal/known_bug_tests.txt line ", number,
                        " names the case ", name, " of ", target, ",",
                        absl::StrReplaceAll(excluded, {{"%s", filter}}), kSee);
  };
  auto instances = [](int number, std::string_view target,
                      std::string_view filter) {
    return absl::StrCat(
        "formal/known_bug_tests.txt line ", number,
        " names the case SlopeClassTest.IsBounded of ", target,
        ", whose --gtest_filter=", filter,
        " names instances of it, and the check does not know how many a "
        "suite has; fix: name a target whose filter does not name "
        "instances (a * in their place runs them all)",
        kSee);
  };
  EXPECT_THAT(
      Judge("a | //t:param_neg_test SlopeClassTest.IsBounded\n"
            "b | //t:param_pos_test SlopeClassTest.IsBounded\n"
            "c | //t:param_one_test SlopeClassTest.IsBounded\n"
            "d | //t:param_neg_test Other.Case\n"
            "e | //t:param_neg_test Orphan.Case\n"
            "f | //t:param_neg_test Plain.Case\n"
            "g | //t:param_other_test SlopeClassTest.IsBounded\n"
            "h | //t:param_wild_test SlopeClassTest.IsBounded\n"
            "i | //t:param_mark_test SlopeClassTest.IsBounded\n",
            {"a", "b", "c", "d", "e", "f", "g", "h", "i"}),
      ElementsAre(
          line(1, "SlopeClassTest.IsBounded", "//t:param_neg_test",
               "-Classes/SlopeClassTest.*:Wide/SlopeClassTest.*"),
          line(2, "SlopeClassTest.IsBounded", "//t:param_pos_test",
               "SlopeTest.*"),
          instances(3, "//t:param_one_test", "Wide/SlopeClassTest.*/3"),
          absl::StrCat(
              "formal/known_bug_tests.txt line 5 names the case "
              "Orphan.Case of //t:param_neg_test, a parameterized case "
              "whose suite has no INSTANTIATE_TEST_SUITE_P in its sources; "
              "fix: name a case whose suite is instantiated there, so the "
              "check can judge the instances against the filter",
              kSee),
          instances(9, "//t:param_mark_test",
                    "Wide/SlopeClassTest.IsBounded/?")));
}

TEST(KnownBugTestsTest, ADisabledCaseNeverRunsUnlessTheTargetRunsThem) {
  std::string disabled =
      " which gtest skips as disabled (a suite or case named DISABLED_...); "
      "fix: rename the case without DISABLED_, or name a target that passes "
      "--gtest_also_run_disabled_tests";
  EXPECT_THAT(
      Judge("a | //t:disabled_test Off.DISABLED_Case\n"
            "b | //t:disabled_test DISABLED_Suite.Case\n"
            "c | //t:disabled_test Plain.Case\n"
            "d | //t:disabled_run_test Off.DISABLED_Case\n"
            "e | //t:disabled_run_test DISABLED_Suite.Case\n",
            {"a", "b", "c", "d", "e"}),
      ElementsAre(
          absl::StrCat("formal/known_bug_tests.txt line 1 names the case "
                       "Off.DISABLED_Case of //t:disabled_test,",
                       disabled, kSee),
          absl::StrCat("formal/known_bug_tests.txt line 2 names the case "
                       "DISABLED_Suite.Case of //t:disabled_test,",
                       disabled, kSee)));
}

// A proof fails if the code makes the mistake; the runs beside it, which show
// that it can fail, say nothing of the code.
TEST(KnownBugTestsTest, AProofIsNamedAlone) {
  EXPECT_THAT(Judge("a | //t:rename_proof_test\n", {"a"}), IsEmpty());
  EXPECT_THAT(
      Judge("a | //t:rename_vacuity_accept_test\n", {"a"}),
      ElementsAre(HasSubstr("names //t:rename_vacuity_accept_test, whose "
                            "sources yield no gtest cases")));
}

TEST(KnownBugTestsTest, AManualTestIsRefused) {
  EXPECT_THAT(
      Judge("a | //t:manual_test DirCacheFSTest.ARelinkKeepsTheRow\n", {"a"}),
      ElementsAre(absl::StrCat(
          "formal/known_bug_tests.txt line 1 names //t:manual_test, which is "
          "tagged manual, so the gate never runs it; fix: name a test that "
          "runs when a change lands (not tagged manual)",
          kSee)));
}

TEST(KnownBugTestsTest, ALimitationRowWithNoStateIsRefused) {
  EXPECT_THAT(
      Judge("a | limitation: F4\n", {"a"}),
      ElementsAre(absl::StrCat(
          "formal/known_bug_tests.txt line 1 names the row F4 as a "
          "limitation, but its file states no state; fix: give the row's "
          "file its state in the fifth field (open or closed), or name "
          "another row",
          kSee)));
}

// No proof: pre-existing host tool test renamed for the five-field format; no
// proof was tried in this cleanup.
TEST(KnownBugTestsTest, TheStateOfARowIsItsFifthField) {
  auto row = [](std::string_view state) {
    return absl::StrCat("F1\td\tw\ttext\t", state, "\n");
  };
  for (std::string_view open :
       {"open", "open [reassigned]", "reopened (russ, 2026-11-04)",
        "held until Knuth", "open: closes when F1630 lands", "in progress",
        "standing", "shelved: russ, 2026-10-24",
        "plan entries written (25.27-emb); open until landed [triage]",
        "open until F12 lands"}) {
    EXPECT_EQ(dcfs::FollowupStateOf(row(open)).row, dcfs::FollowupRow::kOpen)
        << open;
  }
  for (std::string_view closed :
       {"closed", "closed: superseded by F2", "done", "superseded by F3",
        "deleted (russ)", "moot", "obsolete", "answered 2026-12-07", "void",
        "merged 0b58 (2026-10-30)", "done: was open until F12 landed",
        "landed as docs/rules/x.md", "measured 2026-12-11", "duplicate of F2",
        "dropped", "approved: russ"}) {
    EXPECT_EQ(dcfs::FollowupStateOf(row(closed)).row,
              dcfs::FollowupRow::kClosed)
        << closed;
  }
  EXPECT_EQ(dcfs::FollowupStateOf(row("")).row, dcfs::FollowupRow::kNoState);
  EXPECT_EQ(dcfs::FollowupStateOf("F1\td\tw\ttext\n").row,
            dcfs::FollowupRow::kNoState);
  dcfs::FollowupState unknown = dcfs::FollowupStateOf(row(" pending triage "));
  EXPECT_EQ(unknown.row, dcfs::FollowupRow::kUnknown);
  EXPECT_EQ(unknown.status, "pending triage");
}

TEST(KnownBugTestsTest, ALimitationRowWithAnUnknownStateIsRefused) {
  EXPECT_THAT(
      Judge("a | limitation: F5\n", {"a"}),
      ElementsAre(absl::StrCat(
          "formal/known_bug_tests.txt line 1 names the row F5 as a "
          "limitation, but its state `pending triage` is not one the check "
          "knows (tools/known_bug_tests.cc lists them); fix: give the row "
          "one of the listed states, or add the new one to FollowupStateOf "
          "with whether it is open",
          kSee)));
}

TEST(KnownBugTestsTest, TheKnownBugsDeclaredAreTheTestsOfFormal) {
  auto rules = dcfs::ReadGuestGraph(
      absl::StrCat(TestRule("_tlc_test", "//formal:known_bug_a_test"),
                   TestRule("_tlc_test", "//formal/sub:known_bug_b_test"),
                   TestRule("cc_library", "//formal:known_bug_c_test_lib"),
                   TestRule("cc_library", "//formal:known_bug_d_test"),
                   TestRule("_tlc_test", "//formal:other_test"),
                   TestRule("_tlc_test", "//tools:known_bug_e_test"),
                   TestRule("_tlc_test", "//formalx:known_bug_f_test"),
                   TestRule("_tlc_test", "//formal/nocolon")));
  EXPECT_THAT(dcfs::DeclaredKnownBugs(rules),
              UnorderedElementsAre("a", "//formal/sub:known_bug_b_test"));
}

TEST(KnownBugTestsTest, ADisabledCaseIsNotACase) {
  EXPECT_THAT(dcfs::GtestCases("#if 0 // why\nTEST(A, Off) {}\n#if X\nTEST(A, "
                               "Nested) {}\n#endif\n#ifdef Y\n#endif\n"
                               "#ifndef Z\n#endif\nTEST(A, Still) {}\n"
                               "#endif\nTEST(A, On) {}\n"
                               "# if 0\nTEST(B, Off) {}\n#else\nTEST(B, "
                               "Else) {}\n#endif\n"
                               "#if 01\nTEST(C, Other) {}\n#endif\n"
                               "/* TEST(D, Off) {}\n   TEST(D, Off2) {} */\n"
                               "/* x */ TEST(E, After) {}\n"
                               "/* c */ TEST(H, On) {} // tail\n"
                               "#if X\nTEST(J, On) {}\n#endif\n"
                               "#if 0\nTEST(I, Off) {}\n#elif X\n"
                               "TEST(I, Elif) {}\n#endif\n"
                               "// a /* not a comment\nTEST(F, On) {}\n"
                               "TEST(G, On) {} /* TEST(G, Off) */\n"),
              UnorderedElementsAre("A.On", "B.Else", "C.Other", "E.After",
                                   "F.On", "G.On", "H.On", "I.Elif", "J.On"));
}

TEST(KnownBugTestsTest, WhatTheLexerKeepsIsWhatTheCompilerReads) {
  EXPECT_THAT(
      dcfs::GtestCases(
          // An #else of a conditional nested in an #if 0 arm ends nothing.
          "#if 0\n#if X\n#else\nTEST(A, Nested) {}\n#endif\n"
          "TEST(A, Off) {}\n#endif\nTEST(A, On) {}\n"
          // An #if 0 inside a comment is no directive.
          "/*\n#if 0\n*/\nTEST(B, On) {}\n"
          // A comment opener in a string literal opens nothing: not in a
          // plain, a raw or a character literal, and not after a quote
          // that is an apostrophe.
          "const char *k = \"/*\";\nTEST(C, On) {}\n"
          "const char *r = R\"x(/* \")x\";\nTEST(D, On) {}\n"
          "char q = '\"'; char s = '/'; /* \n*/ TEST(E, On) {}\n"
          "int n = 1'000;\nconst char *e = \"a\\\"/*\";\nTEST(F, On) {}\n"
          // A raw string holds no cases, whatever its lines start with.
          "const char *t = R\"x(\n#if 0\nTEST(G, InString) {}\n)x\";\n"
          "TEST(H, On) {}\n"
          // A comment that opens after #endif hides what follows it.
          "#if 0\n#endif /* old:\nTEST(I, Off) {}\n*/\nTEST(J, On) {}\n"
          // An apostrophe in a disabled arm is no character literal.
          "#if 0\ndon't\n#endif\nTEST(K, On) {}\n"
          // A literal that is not closed ends with its line, and a raw
          // string with no `(` is one, and a literal may start a line.
          "const char *u = \"unterminated;\nTEST(L, On) {}\n"
          "const char *v = R\"nope;\nTEST(M, On) {}\n"
          "\"literal\" TEST(N, On) {}\n"),
      UnorderedElementsAre("A.On", "B.On", "C.On", "D.On", "E.On", "F.On",
                           "H.On", "J.On", "K.On", "L.On", "M.On", "N.On"));
}

TEST(KnownBugTestsTest, AKnownBugThatTlcRunsDoesNotListIsRefused) {
  EXPECT_THAT(
      dcfs::TextsOfRealRules(dcfs::UnlistedKnownBugProblems({"a", "b"}, {"a"})),
      ElementsAre(absl::StrCat(
          "the known bug b is a test of //formal that //formal:tlc_runs does "
          "not list, so the table would never ask for its row; fix: declare "
          "it with tlc_test above the tlc_runs suite in formal/BUILD.bazel, "
          "in //formal and not a subpackage, so the suite lists it",
          kSee)));
}

TEST(KnownBugTestsTest, ARowOfNoBugIsRefused) {
  EXPECT_THAT(
      Judge("a | limitation: F1\ngone | limitation: F1\n"
            "unmapped: also_gone\n",
            {"a"}),
      ElementsAre(
          absl::StrCat("formal/known_bug_tests.txt line 2 is a row for gone, "
                       "which is no known bug of the model; fix: delete the "
                       "row, or rename it to the known bug it is for "
                       "(//formal:known_bug_NAME_test is the bug NAME)",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 3 is a row for "
                       "also_gone, which is no known bug of the model; fix: "
                       "delete the row, or rename it to the known bug it is "
                       "for (//formal:known_bug_NAME_test is the bug NAME)",
                       kSee)));
}

TEST(KnownBugTestsTest, ABugWithTwoRowsIsRefused) {
  EXPECT_THAT(
      Judge("a | limitation: F1\nunmapped: a\n", {"a"}),
      ElementsAre(absl::StrCat(
          "formal/known_bug_tests.txt line 2 is a second row for a; fix: "
          "delete one of the rows of a",
          kSee)));
}

TEST(KnownBugTestsTest, ALabelThatIsNoTestIsRefused) {
  EXPECT_THAT(
      Judge("a | //t:lib\nb | //t:missing_test\n", {"a", "b"}),
      ElementsAre(
          absl::StrCat("formal/known_bug_tests.txt line 1 names //t:lib, "
                       "which is not a test target; fix: name the test "
                       "target that fails (a rule of kind `*_test`), spelled "
                       "as its label",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 2 names "
                       "//t:missing_test, which is not a test target; fix: "
                       "name the test target that fails (a rule of kind "
                       "`*_test`), spelled as its label",
                       kSee)));
}

TEST(KnownBugTestsTest, ACaseThatTheTargetDoesNotHaveIsRefused) {
  EXPECT_THAT(
      Judge("a | //t:unit_test DirCacheFSTest.Gone\n"
            "b | //t:guest_test Suite.Case\n"
            "c | //t:unit_test NoDot\n",
            {"a", "b", "c"}),
      ElementsAre(
          absl::StrCat("formal/known_bug_tests.txt line 1 names the case "
                       "DirCacheFSTest.Gone of //t:unit_test, which is not a "
                       "TEST, TEST_F or TEST_P of its sources; fix: spell "
                       "the case as Suite.Case, as the source defines it",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 2 names the case "
                       "Suite.Case of //t:guest_test, which is not a TEST, "
                       "TEST_F or TEST_P of its sources; fix: spell the case "
                       "as Suite.Case, as the source defines it, or name the "
                       "target alone if it is a guest test or a proof",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 3 names the case "
                       "NoDot of //t:unit_test, which is not a TEST, "
                       "TEST_F or TEST_P of its sources; fix: spell the case "
                       "as Suite.Case, as the source defines it",
                       kSee)));
}

TEST(KnownBugTestsTest, ALimitationNeedsAnOpenRow) {
  EXPECT_THAT(
      Judge("a | limitation: F3\nb | limitation: F2\nc | limitation: x\n",
            {"a", "b", "c"}),
      ElementsAre(
          absl::StrCat("formal/known_bug_tests.txt line 1 names the row F3 "
                       "as a limitation, but it has no file "
                       "docs/plan/followups/F3.tsv; fix: name the open row "
                       "that records the limitation (ls "
                       "docs/plan/followups/)",
                       kSee),
          absl::StrCat(
              "formal/known_bug_tests.txt line 2 names the row F2 "
              "as a limitation, but it is closed; fix: name the "
              "open row that records the limitation, or map the "
              "bug to a test, or move it to formal/known_bug_model_only.txt",
              kSee),
          absl::StrCat("formal/known_bug_tests.txt line 3 says `limitation: "
                       "x`, which names no row; fix: write `limitation: "
                       "Fnnnn`",
                       kSee)));
}

// A bug of a scheme whose code doesn't exist yet: the row that brings the code
// can't be closed while the bug has no test.
TEST(KnownBugTestsTest, APlannedBugNeedsTheOpenRowThatBringsItsCode) {
  EXPECT_THAT(
      Judge("a | planned: F1\nb | planned: F2\nc | planned: F3\n"
            "d | planned: x\ne | planned: F4\n",
            {"a", "b", "c", "d", "e"}),
      ElementsAre(
          absl::StrCat("formal/known_bug_tests.txt line 2 names the row F2 "
                       "as the one that brings the code, but it is closed; "
                       "fix: map the bug to the test that fails if the code "
                       "makes the mistake, or name the open row that brings "
                       "the code now",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 3 names the row F3 "
                       "as the one that brings the code, but it has no file "
                       "docs/plan/followups/F3.tsv; fix: name the open row "
                       "that brings the code (ls docs/plan/followups/)",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 4 says `planned: x`, "
                       "which names no row; fix: write `planned: Fnnnn`",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 5 names the row F4 "
                       "as the one that brings the code, but its file states "
                       "no state; fix: give the row's file its state in the "
                       "fifth field (open or closed), or name another row",
                       kSee)));
}

TEST(KnownBugTestsTest, ARowThatIsNotOfTheFormIsRefused) {
  EXPECT_THAT(
      Judge("a |\nb | model-only:\nc | //t:unit_test | model-only: why\n"
            "d | //t:unit_test A.B C.D\nunmapped:\nbare\ne | foo\n"
            "f | limitation: F1x\ng | limitation: G1\n",
            {"a", "b", "bare", "c", "d", "e", "f", "g"}),
      ElementsAre(
          absl::StrCat(
              "formal/known_bug_tests.txt line 1 has no test, reason or "
              "limitation after the bug; fix: write `a | //target "
              "Suite.Case`, `a | limitation: Fnnnn` or `a | planned: Fnnnn`, "
              "or the line `a | WHY` "
              "in formal/known_bug_model_only.txt or, for an old bug, "
              "`unmapped: a`",
              kSee),
          absl::StrCat("formal/known_bug_tests.txt line 2 says `model-only:` "
                       "for b, which this file does not take; fix: move it "
                       "to formal/known_bug_model_only.txt as `b | WHY`, a "
                       "new line of a list that only shrinks: it needs a "
                       "`Grows:` trailer that a reader judges",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 3 mixes a "
                       "`model-only:`, `limitation:` or `planned:` with "
                       "other fields; fix: a row is tests, or one of these",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 4 has the field "
                       "`//t:unit_test A.B C.D`, which is not `//target` or "
                       "`//target Suite.Case`; fix: separate the tests of a "
                       "row with ` | `",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 5 says "
                       "`unmapped:` with no bug; fix: name the bug, or delete "
                       "the line",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 6 has no test, "
                       "reason or limitation after the bug; fix: write "
                       "`bare | //target Suite.Case`, `bare | limitation: "
                       "Fnnnn` or `bare | planned: Fnnnn`, or the line `bare "
                       "| WHY` in "
                       "formal/known_bug_model_only.txt or, for an old bug, "
                       "`unmapped: bare`",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 7 has the field "
                       "`foo`, which is not `//target` or `//target "
                       "Suite.Case`; fix: separate the tests of a row with "
                       "` | `",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 8 says "
                       "`limitation: F1x`, which names no row; fix: write "
                       "`limitation: Fnnnn`",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 9 says "
                       "`limitation: G1`, which names no row; fix: write "
                       "`limitation: Fnnnn`",
                       kSee)));
}

// The path from the test's working directory (the root of its runfiles) of a
// source file's label.
std::string PathOf(const std::string &label) {
  size_t colon = label.find(':');
  return absl::StrCat(label.substr(2, colon - 2), "/", label.substr(colon + 1));
}

// The text of a file, or none.
std::optional<std::string> Slurp(const std::string &path) {
  absl::StatusOr<std::string> text = dcfs::ReadFileToString(path);
  return text.ok() ? std::optional<std::string>(*std::move(text))
                   : std::nullopt;
}

// The text of the file a variable names; the test fails if it is not read.
std::string ReadFile(std::string_view variable) {
  std::optional<std::string> text = Slurp(dcfs::RequiredVariable(variable));
  EXPECT_TRUE(text.has_value()) << variable << " is not read";
  return text.has_value() ? *std::move(text) : "";
}

// The tab-separated status of a follow-up row starts with `open` while the
// row is open (docs/plan/followups/README.md).
constexpr size_t kFewestKnownBugs = 100;
constexpr size_t kFewestCases = 100;

std::optional<std::string> TextOfRow(const std::string &id) {
  return Slurp(absl::StrCat("docs/plan/followups/", id, ".tsv"));
}

TEST(RealTreeTest, TheTableMatchesTheModelAndTheTests) {
  absl::btree_set<std::string> bugs;
  for (std::string_view label :
       absl::StrSplit(ReadFile("KNOWN_BUGS"), '\n', absl::SkipEmpty())) {
    std::string name = dcfs::KnownBugName(label);
    ASSERT_FALSE(name.empty()) << label;
    bugs.insert(name);
  }
  ASSERT_THAT(bugs.size(), testing::Gt(kFewestKnownBugs));
  auto rules = dcfs::ReadGuestGraph(ReadFile("TEST_GRAPH"));
  ASSERT_THAT(rules.size(), testing::Gt(0u));
  absl::btree_set<std::string> declared = dcfs::DeclaredKnownBugs(rules);
  // A filter that matches nothing would pass silently.
  ASSERT_THAT(declared.size(), testing::Gt(kFewestKnownBugs));
  std::vector<dcfs::Refusal> unlisted =
      dcfs::UnlistedKnownBugProblems(declared, bugs);
  EXPECT_THAT(unlisted, IsEmpty()) << dcfs::Report(unlisted);
  std::vector<dcfs::Refusal> problems = dcfs::KnownBugTestsProblems(
      ReadFile("KNOWN_BUG_TESTS"), ReadFile("KNOWN_BUG_MODEL_ONLY"), bugs,
      rules, [](const std::string &label) { return Slurp(PathOf(label)); },
      TextOfRow);
  EXPECT_THAT(problems, IsEmpty()) << dcfs::Report(problems);
}

TEST(RealTreeTest, ADirCacheFsTestYieldsItsCases) {
  auto rules = dcfs::ReadGuestGraph(ReadFile("TEST_GRAPH"));
  absl::btree_set<std::string> cases = dcfs::TestCases(
      "//dcfs:dir_cache_fs_test", rules,
      [](const std::string &label) { return Slurp(PathOf(label)); });
  EXPECT_THAT(cases.size(), testing::Gt(kFewestCases));
  EXPECT_THAT(cases,
              testing::IsSupersetOf(
                  {"DirCacheFSTest.CommonRequestsMatchTheModel",
                   "DirCacheFSTest.RenameFlagsAndRefusalsMatchTheModel",
                   "DirCacheFSTest.CrashBetweenUnlinkAndPhase3LeavesNoRow",
                   "DirCacheFSTest.RemovedFileIsServedUntilItsLastForget"}));
  // Of a fixture that is declared in a header.
  EXPECT_THAT(dcfs::TestCases("//dcfs:dir_cache_fs_times_test", rules,
                              [](const std::string &label) {
                                return Slurp(PathOf(label));
                              }),
              testing::IsSupersetOf(
                  {"AtimeTest.ReadThenStatServesTheBackingsAtimeExactly",
                   "AtimeTest.OpenThatReadsNothingLeavesTheAtime",
                   "AtimeTest.GetattrWhileHeldServesTheRead",
                   "AtimeTest.NoatimeFlagIsRespected"}));
}

// No proof: none was tried, as the subject is the guest graph of the tree's
// own BUILD files, a file that a build writes and no symbolic run can hold.
TEST(RealTreeTest, ASweepsFilterLeavesOutTheOtherSweepsOfItsFile) {
  auto rules = dcfs::ReadGuestGraph(ReadFile("TEST_GRAPH"));
  absl::StatusOr<std::optional<std::string>> filter =
      dcfs::GtestFilterOf("//dcfs:dir_cache_fs_interrupt_sweep_test", rules);
  ASSERT_THAT(filter, IsOk());
  if (!filter->has_value()) FAIL() << "no filter";
  const std::string &text = **filter;
  EXPECT_FALSE(dcfs::GtestFilterRuns(text, "FaultSitesTest.AnyCase"));
  EXPECT_TRUE(dcfs::GtestFilterRuns(text, "InterruptSweepTest.AnyCase"));
  absl::StatusOr<std::optional<std::string>> sweep =
      dcfs::GtestFilterOf("//dcfs:dir_cache_fs_fault_sites_test", rules);
  ASSERT_THAT(sweep, IsOk());
  if (!sweep->has_value()) FAIL() << "no filter";
  EXPECT_TRUE(dcfs::GtestFilterRuns(**sweep, "FaultSitesTest.AnyCase"));
}

// The unit trace tests run dir_cache_fs_test's binary, through the initramfs
// that packs it, with a filter of their own.
TEST(RealTreeTest, ATraceTestYieldsTheCasesAndTheFilterOfItsBinary) {
  auto rules = dcfs::ReadGuestGraph(ReadFile("TEST_GRAPH"));
  for (std::string_view name : {"dir_cache_fs_trace_a_test"}) {
    std::string label = absl::StrCat("//dcfs:", name);
    ASSERT_TRUE(rules.contains(label)) << label;
    EXPECT_THAT(dcfs::TestCases(label, rules,
                                [](const std::string &source) {
                                  return Slurp(PathOf(source));
                                })
                    .size(),
                testing::Gt(kFewestCases))
        << label;
    absl::StatusOr<std::optional<std::string>> filter =
        dcfs::GtestFilterOf(label, rules);
    ASSERT_THAT(filter, IsOk()) << label;
    EXPECT_TRUE(filter->has_value()) << label;
  }
}

// CrashSweepTest is a TEST_P instantiated as Cases: the crash target runs
// Cases/CrashSweepTest.*, and the filter of another target of its file does
// not.
TEST(RealTreeTest, AParameterizedCaseIsJudgedByItsInstancesInTheTree) {
  auto rules = dcfs::ReadGuestGraph(ReadFile("TEST_GRAPH"));
  std::string table =
      "crash_a | //dcfs:dir_cache_fs_fault_sites_test "
      "CrashSweepTest.EachCrashIsRecoveredFrom\n"
      "crash_b | //dcfs:dir_cache_fs_crash_sites_test "
      "CrashSweepTest.EachCrashIsRecoveredFrom\n";
  std::vector<dcfs::Refusal> problems = dcfs::KnownBugTestsProblems(
      table, "", {"crash_a", "crash_b"}, rules,
      [](const std::string &label) { return Slurp(PathOf(label)); }, TextOfRow);
  ASSERT_EQ(problems.size(), 1u) << dcfs::Report(problems);
  EXPECT_THAT(
      problems.front().text(),
      testing::StartsWith("formal/known_bug_tests.txt line 1 names the case "
                          "CrashSweepTest.EachCrashIsRecoveredFrom of "
                          "//dcfs:dir_cache_fs_fault_sites_test, which the "
                          "test's --gtest_filter=FaultSitesTest.*"));
}

TEST(RealTreeTest, TheUnmappedRowsOnlyShrink) {
  absl::StatusOr<std::optional<dcfs::ShrinkMarker>> marker =
      dcfs::ParseShrinkMarker(ReadFile("KNOWN_BUG_TESTS"));
  ASSERT_THAT(marker, IsOk());
  if (!marker->has_value()) FAIL() << "no marker";
  const dcfs::ShrinkMarker &found = **marker;
  EXPECT_EQ(found.format, dcfs::ListFormat::kBars);
  EXPECT_EQ(found.key_fields, 1);
  EXPECT_THAT(found.prefixes, ElementsAre(dcfs::kKnownBugUnmappedPrefix));
}

TEST(RealTreeTest, TheModelOnlyClaimsOnlyShrink) {
  absl::StatusOr<std::optional<dcfs::ShrinkMarker>> marker =
      dcfs::ParseShrinkMarker(ReadFile("KNOWN_BUG_MODEL_ONLY"));
  ASSERT_THAT(marker, IsOk());
  if (!marker->has_value()) FAIL() << "no marker";
  const dcfs::ShrinkMarker &found = **marker;
  EXPECT_EQ(found.format, dcfs::ListFormat::kLines);
  EXPECT_THAT(found.prefixes, IsEmpty());
}

}  // namespace
