// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/query_files.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/style/rule_fixes.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

constexpr std::string_view kTidy =
    "Checks: >\n  -*,\n  google-*,\n  misc-*\nWarningsAsErrors: '*'\n"
    "CheckOptions:\n  misc-a.B: 1\n";
constexpr std::string_view kFunctions =
    "# the function listing\n"
    "let ours isExpansionInFileMatching(\"(^|/)dcfs/\")\n"
    "match functionDecl(isDefinition(), ours, "
    "hasBody(compoundStmt().bind(\"function_body\")))"
    ".bind(\"function_with_body\")\n";

QueryFiles WithBannedStd(std::string_view text) {
  return {{std::string(kFunctionsFile), std::string(kFunctions)},
          {"banned_std", std::string(text)}};
}

TEST(TidyConfigTest, EnablesTheMatchersAfterTheCatchAllDenial) {
  ASSERT_OK_AND_ASSIGN(
      std::string config,
      TidyConfig(kTidy,
                 {{std::string(kFunctionsFile), std::string(kFunctions)}}, ""));
  EXPECT_THAT(config,
              AllOf(HasSubstr("Checks: >\n  -*,\n  custom-*,\n  google-*,"),
                    HasSubstr("CheckOptions:\n  misc-a.B: 1\n")));
}

TEST(TidyConfigTest, AMatcherIsACheckBehindThePrelude) {
  ASSERT_OK_AND_ASSIGN(
      std::string config,
      TidyConfig(kTidy,
                 WithBannedStd("# comment\nlet bad namedDecl(hasName(\"x\"))\n"
                               "match varDecl(hasType(bad),\n"
                               "  ours).bind(\"banned_std\")\n"),
                 ""));
  EXPECT_THAT(
      config,
      HasSubstr("  - Name: banned-std\n"
                "    Query: |\n"
                "      let ours isExpansionInFileMatching(\"(^|/)dcfs/\")\n"
                "      let bad namedDecl(hasName(\"x\"))\n"
                "      match varDecl(hasType(bad),   ours)"
                ".bind(\"banned_std\")\n"
                "    Diagnostic:\n"
                "      - BindName: banned_std\n"
                "        Message: \"banned_std\"\n"
                "        Level: Warning\n"));
}

TEST(TidyConfigTest, TheListingHasADiagnosticPerKindAndItsLetsOnce) {
  ASSERT_OK_AND_ASSIGN(
      std::string config,
      TidyConfig(kTidy,
                 {{std::string(kFunctionsFile), std::string(kFunctions)}}, ""));
  EXPECT_THAT(config, HasSubstr("  - Name: function\n"
                                "    Query: |\n"
                                "      let ours isExpansionInFileMatching"
                                "(\"(^|/)dcfs/\")\n"
                                "      match functionDecl("));
  EXPECT_THAT(config,
              AllOf(HasSubstr("      - BindName: function_with_body\n"),
                    HasSubstr("      - BindName: function_body\n"),
                    Not(HasSubstr("      - BindName: function_bodiless\n"))));
}

TEST(TidyConfigTest, WithNoListingAMatcherStandsAlone) {
  ASSERT_OK_AND_ASSIGN(
      std::string config,
      TidyConfig(kTidy, {{"banned_std", "match x().bind(\"banned_std\")\n"}},
                 ""));
  EXPECT_THAT(config, AllOf(HasSubstr("  - Name: banned-std\n"),
                            Not(HasSubstr("let ours"))));
}

TEST(TidyConfigTest, GivesTheMatchersTheLibcNames) {
  ASSERT_OK_AND_ASSIGN(
      std::string config,
      TidyConfig(kTidy, WithBannedStd("match x().bind(\"banned_std\")\n"),
                 "# names\nopen\nclose\n"));
  EXPECT_THAT(
      config,
      HasSubstr("      let failingLibc hasAnyName(\"open\", \"close\")\n"));
}

// The configuration is an input of every style action.
TEST(TidyConfigTest, LeavesOutTheCommentsOfClangTidy) {
  QueryFiles queries = {{std::string(kFunctionsFile), std::string(kFunctions)}};
  ASSERT_OK_AND_ASSIGN(std::string plain, TidyConfig(kTidy, queries, ""));
  ASSERT_OK_AND_ASSIGN(
      std::string commented,
      TidyConfig(absl::StrCat("# why\n",
                              absl::StrReplaceAll(
                                  kTidy, {{"CheckOptions:\n",
                                           "# more\nCheckOptions:\n  # x\n"}})),
                 queries, ""));
  EXPECT_THAT(commented, Eq(plain));
}

TEST(TidyConfigTest, RefusesAFileThatIsNoCheck) {
  EXPECT_THAT(
      TidyConfig(kTidy,
                 WithBannedStd("set output diag\n"
                               "match x().bind(\"banned_std\")\n"),
                 ""),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("banned_std.query"), HasSubstr("`set`"))));
  EXPECT_THAT(TidyConfig(kTidy, WithBannedStd("let a functionDecl()\n"), ""),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("banned_std.query has no `match`")));
  EXPECT_THAT(
      TidyConfig(kTidy, WithBannedStd("match x().bind(\"other\")\n"), ""),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("never binds the name banned_std")));
}

TEST(TidyConfigTest, RefusesAConfigurationWithNoCatchAllDenial) {
  EXPECT_THAT(
      TidyConfig("Checks: misc-*\n",
                 {{std::string(kFunctionsFile), std::string(kFunctions)}}, ""),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("`-*,`")));
}

std::string OursLet() {
  return absl::StrCat("let ours isExpansionInFileMatching(\"(^|/)",
                      kOurPaths.substr(1), "\")\n");
}

// Every matcher's file, with nothing wrong of any.
QueryFiles GoodFiles() {
  QueryFiles files = {{std::string(kFunctionsFile), OursLet()}};
  for (std::string_view rule : MatcherRules()) {
    files.try_emplace(rule, "# docs/style.md 1.2: why.\nmatch x, ours\n");
  }
  return files;
}

// The problems when banned_libc and, after it, banned_std have these texts.
std::vector<std::string> ProblemsOf(std::string_view text,
                                    std::string_view later = "match x, ours") {
  QueryFiles files = GoodFiles();
  files["banned_libc"] = absl::StrCat("# docs/style.md\n", text, "\n");
  files["banned_std"] = absl::StrCat("# docs/style.md\n", later, "\n");
  return QueryFileProblems(files);
}

TEST(QueryFileProblemsTest, AFileForEachRuleThatNamesItsSectionHasNone) {
  EXPECT_THAT(QueryFileProblems(GoodFiles()), IsEmpty());
}

TEST(QueryFileProblemsTest, NamesAFileMissingStrayOrWithNoSection) {
  QueryFiles files = GoodFiles();
  files["banned_std"] = "# a comment\nmatch x, ours\n";
  files["stray"] = "# docs/style.md\nmatch x, ours\n";
  files.erase("status_uninitialized");
  EXPECT_THAT(QueryFileProblems(files),
              ElementsAre(HasSubstr("banned_std.query: the leading comment"),
                          HasSubstr("stray.query is not in kMatcherFixes"),
                          HasSubstr("status_uninitialized.query is missing")));
}

TEST(QueryFileProblemsTest, AnExemptionIsNoFilter) {
  EXPECT_THAT(ProblemsOf("let ex isExpansionInFileMatching(\"x\")\n"
                         "match z, ours, unless(ex), "
                         "unless(isExpansionInFileMatching(\"(^|/)b[.]cc$\"))",
                         "# isExpansionInFileMatching(\"x\")\n"
                         "match q, ours, hasName(\"isExpansionInMainFile\")"),
              IsEmpty());
}

TEST(QueryFileProblemsTest, AFilterOfAMatchersOwnIsRefused) {
  for (std::string_view filter :
       {"isExpansionInFileMatching(\"(^|/)(dcfs|tools)/\")",
        "isExpansionInFileMatching( \"x\")", "isExpansionInMainFile()",
        "isExpansionInSystemHeader()",
        "unless(unless(isExpansionInFileMatching(\"x\")))"}) {
    for (std::string_view match : {"match", "  m"}) {
      EXPECT_THAT(ProblemsOf(absl::StrCat(match, " y, ours, ", filter)),
                  ElementsAre(HasSubstr("a path filter of its own")))
          << filter;
    }
  }
}

// clang-query runs the files in one session, so a `let` is seen by every file
// that follows.
TEST(QueryFileProblemsTest, AFilterInALetIsOne) {
  EXPECT_THAT(ProblemsOf("  l narrow isExpansionInMainFile()\nmatch y, ours",
                         "match z, ours, narrow"),
              SizeIs(1));
  EXPECT_THAT(ProblemsOf("l one isExpansionInMainFile()\n"
                         "  l two allOf(one, anything())\nmatch y, ours, two"),
              SizeIs(1));
  EXPECT_THAT(ProblemsOf("let ex unless(isExpansionInMainFile())\n"
                         "match y, ours, unless(ex)"),
              SizeIs(1));
}

TEST(QueryFileProblemsTest, StringsAndCommentsHideAndShowNothing) {
  EXPECT_THAT(
      ProblemsOf("match y, ours, hasName(\"a\\\"b(isExpansionInMainFile\")\n"
                 "# unless("),
      IsEmpty());
  EXPECT_THAT(ProblemsOf("match y, ours # isExpansionInMainFile()"), IsEmpty());
  EXPECT_THAT(ProblemsOf("match y(ours # isExpansionInMainFile(\n  )"),
              IsEmpty());
  EXPECT_THAT(ProblemsOf("match y(ours, hasName(\"#\"))"), IsEmpty());
  EXPECT_THAT(ProblemsOf("match y, ours, hasName(\"a\\\"b(\"), "
                         "isExpansionInMainFile() # unless("),
              SizeIs(1));
  EXPECT_THAT(ProblemsOf("match y(ours,\n  isExpansionInMainFile())"),
              SizeIs(1));
  EXPECT_THAT(ProblemsOf("match y(ours, unless(anything() # )\n"
                         "  ), isExpansionInMainFile())"),
              SizeIs(1));
  EXPECT_THAT(
      ProblemsOf("match y(ours, hasName(\"#\"), isExpansionInMainFile())"),
      SizeIs(1));
}

TEST(QueryFileProblemsTest, ACommandThatDoesNotCloseIsReadToTheEnd) {
  EXPECT_THAT(ProblemsOf("match y, ours", "match z(ours, hasName(\"a"),
              IsEmpty());
  EXPECT_THAT(
      ProblemsOf("match y, ours", "match z(ours, isExpansionInMainFile()"),
      SizeIs(1));
  EXPECT_THAT(ProblemsOf("match y), ours, isExpansionInMainFile()"), SizeIs(1));
}

TEST(QueryFileProblemsTest, ANameMayHoldAnUnderscore) {
  EXPECT_THAT(ProblemsOf("let main_file isExpansionInMainFile()\n"
                         "match y, ours, main_file"),
              SizeIs(1));
}

TEST(QueryFileProblemsTest, AnotherCommandNarrowsNothing) {
  EXPECT_THAT(ProblemsOf("set output isExpansionInMainFile()\nmatch y, ours"),
              IsEmpty());
}

TEST(QueryFileProblemsTest, AMatchThatDoesNotSayOursIsRefused) {
  EXPECT_THAT(ProblemsOf("match x"), ElementsAre(HasSubstr("says no `ours`")));
}

TEST(QueryFileProblemsTest, OursIsDefinedOnceAsOurPaths) {
  constexpr std::string_view kWant = "needs exactly one command `let ours ";
  QueryFiles files = GoodFiles();
  files[kFunctionsFile] = "match x\n";
  EXPECT_THAT(QueryFileProblems(files), ElementsAre(HasSubstr(kWant)));
  files[kFunctionsFile] = absl::StrReplaceAll(OursLet(), {{"debian|", ""}});
  EXPECT_THAT(QueryFileProblems(files), ElementsAre(HasSubstr(kWant)));
  EXPECT_THAT(ProblemsOf(absl::StrCat(OursLet(), "match y, ours")),
              ElementsAre(HasSubstr(kWant)));
  EXPECT_THAT(ProblemsOf(" l ours anything()\nmatch y, ours"),
              ElementsAre(HasSubstr(kWant)));
}

TEST(QueryFileProblemsTest, TheBackingLayersMatcherHasAScopeOfItsOwn) {
  QueryFiles files = GoodFiles();
  files[kDoorCallRule] =
      "# docs/style.md\nmatch y, isExpansionInFileMatching(\"x\")\n";
  EXPECT_THAT(QueryFileProblems(files), IsEmpty());
}

constexpr std::string_view kAsksForAType =
    "# docs/style.md 1.2\nmatch varDecl(hasType(recordDecl()))\n";

std::vector<std::string> AliasProblems(std::string_view query,
                                       std::string_view fixture) {
  return AliasFixtureProblems(
      {{"rule", std::string(query)}},
      {{"tools/style_matchers/rule_bad.cc", std::string(fixture)}});
}

TEST(AliasFixtureProblemsTest, AMarkedLineThroughAnAliasIsEnough) {
  EXPECT_THAT(AliasProblems(kAsksForAType,
                            "using Name = Table;\nvoid F(Name &t) {\n"
                            "  for (auto x : t) {}  // HIT\n}\n"),
              IsEmpty());
}

TEST(AliasFixtureProblemsTest, AFixtureWithoutOneIsRefused) {
  std::string far = "using Name = Table;\nName x;\n";
  constexpr int kFarLines = 12;
  for (int line = 0; line < kFarLines; ++line) {
    absl::StrAppend(&far, "int pad;\n");
  }
  absl::StrAppend(&far, "int x;  // HIT\n");
  for (std::string_view fixture :
       {std::string_view(""), std::string_view("int x;  // HIT\n"),
        std::string_view("using Name = Table;\nint other;  // HIT\n"),
        std::string_view(far),
        std::string_view("using Name = Table;\nint x;\n")}) {
    EXPECT_THAT(AliasProblems(kAsksForAType, fixture),
                ElementsAre(AllOf(HasSubstr("rule.query asks for a type"),
                                  HasSubstr("`# alias: WHY`"))))
        << fixture;
  }
  EXPECT_THAT(AliasFixtureProblems({{"rule", std::string(kAsksForAType)}}, {}),
              SizeIs(1));
}

TEST(AliasFixtureProblemsTest, AMatcherThatNeedsNoneHasNone) {
  EXPECT_THAT(AliasProblems("match varDecl(hasName(\"x\"))\n", ""), IsEmpty());
  EXPECT_THAT(AliasProblems("# a note on hasType(x)\nmatch varDecl()\n", ""),
              IsEmpty());
  EXPECT_THAT(
      AliasProblems(
          absl::StrCat("# alias: the type is desugared\n", kAsksForAType), ""),
      IsEmpty());
  EXPECT_THAT(
      AliasFixtureProblems(
          {{std::string(kFunctionsFile), std::string(kAsksForAType)}}, {}),
      IsEmpty());
}

constexpr std::string_view kTwinQuery =
    "match callExpr(callee(functionDecl(hasAnyName("
    "\"::bedrock::syscalls::read\", "
    "\"::bedrock::syscalls::name_to_handle_at\"))))";

std::vector<StyleFinding> DoorCalls(
    const std::vector<std::string_view> &sources) {
  std::vector<StyleFinding> calls;
  calls.reserve(sources.size());
  for (std::string_view source : sources) {
    calls.push_back({.file = "bedrock/backing_syscalls.cc",
                     .line = 1,
                     .column = 1,
                     .rule = std::string(kDoorCallRule),
                     .message = std::string(source)});
  }
  return calls;
}

TEST(TwinListProblemsTest, NamesExactlyTheCalledFunctions) {
  std::vector<std::string_view> calls = {
      "  return syscalls::read(fd, buf, count);",
      "  return syscalls::name_to_handle_at(dirfd,"};
  EXPECT_THAT(TwinListProblems(kTwinQuery, DoorCalls(calls)), IsEmpty());
  EXPECT_THAT(
      TwinListProblems(absl::StrReplaceAll(kTwinQuery, {{"::read", "::pread"}}),
                       DoorCalls(calls)),
      ElementsAre(HasSubstr("does not list syscalls::read,"),
                  HasSubstr("lists syscalls::pread,")));
  calls.emplace_back("  return syscalls::fdatasync(fd);");
  EXPECT_THAT(TwinListProblems(kTwinQuery, DoorCalls(calls)),
              ElementsAre(HasSubstr("does not list syscalls::fdatasync,")));
}

TEST(TwinListProblemsTest, AnEmptyListOrNoCallIsRefused) {
  EXPECT_THAT(TwinListProblems("", DoorCalls({"syscalls::read(fd)"})),
              SizeIs(1));
  EXPECT_THAT(TwinListProblems(kTwinQuery, {}), SizeIs(1));
  EXPECT_THAT(TwinListProblems(kTwinQuery, DoorCalls({"  return read(fd);"})),
              SizeIs(1));
  std::vector<StyleFinding> of_another_rule = DoorCalls({"syscalls::read(fd)"});
  of_another_rule[0].rule = "misc-a";
  EXPECT_THAT(TwinListProblems(kTwinQuery, of_another_rule), SizeIs(1));
}

constexpr std::string_view kRawQuery =
    "# comment \"::ignored\"\n"
    "let rawLibc namedDecl(hasAnyName(\"open\", \"close\", \"time\"))\n"
    "let other namedDecl(hasAnyName(\"::unrelated\", \"unrelated2\"))\n";

TEST(RawNameProblemsTest, TheTwoListsAreOne) {
  EXPECT_THAT(RawNameProblems(kRawQuery, "# a comment\nopen\nclose\n\ntime\n"),
              IsEmpty());
  EXPECT_THAT(RawNameProblems(kRawQuery, "open\nclose\ntime\nfsync\n"),
              ElementsAre(HasSubstr("raw_syscall.query does not list fsync,")));
  EXPECT_THAT(RawNameProblems(kRawQuery, "open\nclose\n"),
              ElementsAre(HasSubstr("raw_syscall.query lists time,")));
  EXPECT_THAT(RawNameProblems(kRawQuery, "open\nclose\ntime\nopen\n"),
              ElementsAre(HasSubstr("names open twice")));
}

TEST(RawNameProblemsTest, AnEmptyOneIsRefused) {
  EXPECT_THAT(RawNameProblems("", "open\n"), SizeIs(1));
  EXPECT_THAT(RawNameProblems(kRawQuery, "# none\n"), SizeIs(1));
}

}  // namespace
}  // namespace dcfs
