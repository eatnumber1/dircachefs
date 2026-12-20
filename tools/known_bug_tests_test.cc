// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// formal/known_bug_tests.txt has a row for each known bug of the model, and
// each row says which code tests fail if the code made that mistake (or why
// there are none): the refusals of tools/known_bug_tests.h are seen here on
// small tables, then the real table is judged against the real tree. Reads
// //tools:test_graph, the tree's C++ sources and the follow-up rows from its
// runfiles.
#include "tools/known_bug_tests.h"

#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/grows.h"
#include "tools/guest_test_graph.h"
#include "tools/refusal.h"
#include "tools/refusal_testonly.h"
#include "tools/test_environment.h"

namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// A test rule of the graph with its sources, as a genquery prints it.
std::string TestRule(std::string_view kind, std::string_view name,
                     std::string_view source = "", bool manual = false) {
  std::string srcs = manual ? "<list name=\"tags\">\n<string "
                              "value=\"manual\"/>\n</list>\n"
                            : "";
  if (!source.empty()) {
    srcs += absl::StrCat("<list name=\"srcs\">\n<label value=\"", source,
                         "\"/>\n</list>\n");
  }
  return absl::StrCat("<rule class=\"", kind, "\" name=\"", name, "\">\n", srcs,
                      "</rule>\n");
}

constexpr std::string_view kUnitSource =
    "TEST_F(DirCacheFSTest, ARelinkKeepsTheRow) {}\n"
    "TEST(DeadConnectionTest, NothingIsClosed) {}\n";

// The graph the cases share: a unit test with sources, a guest test with
// none, a library (no test) and a model test.
std::map<std::string, dcfs::GuestRule> Graph() {
  return dcfs::ReadGuestGraph(
      absl::StrCat(TestRule("cc_test", "//t:unit_test", "//t:unit_test.cc"),
                   TestRule("_host_sh_test", "//t:guest_test"),
                   TestRule("cc_library", "//t:lib", "//t:lib.cc"),
                   TestRule("cc_test", "//t:nosrc_test", "//t:missing.cc"),
                   TestRule("cc_test", "//t:hdr_test", "//t:unit_test.h"),
                   TestRule("cc_test", "//t:manual_test", "//t:unit_test.cc",
                            /*manual=*/true),
                   TestRule("py_test", "//t:other_test", "//t:other.py")));
}

std::vector<std::string> Judge(std::string_view table,
                               const std::set<std::string> &bugs,
                               std::string_view model_only = "") {
  std::map<std::string, dcfs::GuestRule> rules = Graph();
  return dcfs::TextsOfRealRules(dcfs::KnownBugTestsProblems(
      table, model_only, bugs, rules,
      [](const std::string &label) -> std::optional<std::string> {
        if (label == "//t:unit_test.cc") return std::string(kUnitSource);
        if (label == "//t:lib.cc") return std::string(kUnitSource);
        if (label == "//t:unit_test.h") return std::string(kUnitSource);
        return std::nullopt;
      },
      [](const std::string &row) -> std::optional<std::string> {
        if (row == "F1") return "F1\td\to\tw\tt\topen\n";
        if (row == "F2") return "F2\td\to\tw\tt\tclosed\n";
        if (row == "F4") return "F4\td\to\tw\tt\t\n";
        if (row == "F5") return "F5\td\to\tw\tt\tpending triage\n";
        return std::nullopt;
      }));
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
  EXPECT_THAT(Judge("# header\n\n"
                    "a | //t:unit_test DirCacheFSTest.ARelinkKeepsTheRow\n"
                    "b | //t:unit_test DeadConnectionTest.NothingIsClosed | "
                    "//t:guest_test\n"
                    "d | limitation: F1\n"
                    "unmapped: e\n"
                    "f | //t:other_test\n",
                    {"a", "b", "c", "d", "e", "f"},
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
      Judge("a | //t:unit_test\nb | //t:hdr_test\nc | //t:hdr_test X.Y\n",
            {"a", "b", "c"}),
      ElementsAre(
          absl::StrCat("formal/known_bug_tests.txt line 1 names //t:unit_test "
                       "with no case, but it has 2 gtest cases, so naming it "
                       "alone claims that any of them fails; fix: name the "
                       "case that fails, `//t:unit_test Suite.Case`; a "
                       "target with no gtest cases (a guest shell test) is "
                       "named alone",
                       kSee),
          absl::StrCat("formal/known_bug_tests.txt line 3 names the case X.Y "
                       "of //t:hdr_test, which is not a TEST, TEST_F or "
                       "TEST_P of its sources; fix: spell the case as "
                       "Suite.Case, as the source defines it, or name the "
                       "target alone if it is a guest test",
                       kSee)));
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
          "file its state in the sixth field (open or closed), or name "
          "another row",
          kSee)));
}

TEST(KnownBugTestsTest, TheStateOfARowIsItsSixthField) {
  auto row = [](std::string_view state) {
    return absl::StrCat("F1\td\to\tw\ttext\t", state, "\n");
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
  EXPECT_EQ(dcfs::FollowupStateOf("F1\td\to\n").row,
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

TEST(KnownBugTestsTest, ASourceOfAnotherTypeHasNoCases) {
  EXPECT_THAT(Judge("a | //t:hdr_test\n", {"a"}), IsEmpty());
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
                       "target alone if it is a guest test",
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
              "Suite.Case` or `a | limitation: Fnnnn`, or the line `a | WHY` "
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
                       "`model-only:` or `limitation:` with other fields; "
                       "fix: a row is tests, or one reason, or one "
                       "limitation",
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
                       "`bare | //target Suite.Case` or `bare | limitation: "
                       "Fnnnn`, or the line `bare | WHY` in "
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
  std::optional<std::string> path = dcfs::TestVariable(variable);
  EXPECT_TRUE(path.has_value()) << variable;
  std::optional<std::string> text = Slurp(path.value_or(""));
  EXPECT_TRUE(text.has_value()) << variable;
  return text.value_or("");
}

// The tab-separated status of a follow-up row starts with `open` while the
// row is open (docs/plan/followups/README.md).
constexpr size_t kFewestKnownBugs = 100;

std::optional<std::string> TextOfRow(const std::string &id) {
  return Slurp(absl::StrCat("docs/plan/followups/", id, ".tsv"));
}

TEST(RealTreeTest, TheTableMatchesTheModelAndTheTests) {
  std::set<std::string> bugs;
  for (std::string_view label :
       absl::StrSplit(ReadFile("KNOWN_BUGS"), '\n', absl::SkipEmpty())) {
    std::string name = dcfs::KnownBugName(label);
    ASSERT_FALSE(name.empty()) << label;
    bugs.insert(name);
  }
  ASSERT_THAT(bugs.size(), testing::Gt(kFewestKnownBugs));
  auto rules = dcfs::ReadGuestGraph(ReadFile("TEST_GRAPH"));
  ASSERT_THAT(rules.size(), testing::Gt(0u));
  std::set<std::string> declared = dcfs::DeclaredKnownBugs(rules);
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

TEST(RealTreeTest, TheUnmappedRowsOnlyShrink) {
  absl::StatusOr<std::optional<dcfs::ShrinkMarker>> marker =
      dcfs::ParseShrinkMarker(ReadFile("KNOWN_BUG_TESTS"));
  ASSERT_THAT(marker, IsOk());
  dcfs::ShrinkMarker found = marker->value_or(dcfs::ShrinkMarker{});
  EXPECT_EQ(found.format, dcfs::ListFormat::kBars);
  EXPECT_EQ(found.key_fields, 1);
  EXPECT_EQ(found.prefix, dcfs::kKnownBugUnmappedPrefix);
}

TEST(RealTreeTest, TheModelOnlyClaimsOnlyShrink) {
  absl::StatusOr<std::optional<dcfs::ShrinkMarker>> marker =
      dcfs::ParseShrinkMarker(ReadFile("KNOWN_BUG_MODEL_ONLY"));
  ASSERT_THAT(marker, IsOk());
  dcfs::ShrinkMarker found = marker->value_or(dcfs::ShrinkMarker{});
  EXPECT_EQ(found.format, dcfs::ListFormat::kLines);
  EXPECT_EQ(found.prefix, "");
}

}  // namespace
