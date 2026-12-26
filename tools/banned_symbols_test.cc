// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The shipped //dcfs:main references no banned symbol, and the check of that
// can fail: the fixture (banned_symbols_fixture.cc) breaks the real deny list.
#include "tools/banned_symbols.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/glob_match.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/process_runner.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;

constexpr std::string_view kFix =
    "; fix: remove it from our code; a use that does not break the rule (a "
    "syscalls wrapper, startup-only code, a test-only wrapper, a third-party "
    "library) takes an allow line in tools/banned_symbols.txt saying why, "
    "with a `Grows:` trailer (docs/rules/process/test-weakening.md); a crash "
    "symbol in dcfs's own code needs russ's approval (docs/style.md 1.6b)";

std::vector<std::string> SplitList(std::string_view text, char separator) {
  return absl::StrSplit(text, separator, absl::SkipWhitespace());
}

// The members of `problems` about `symbol`.
std::vector<std::string> About(const std::vector<std::string> &problems,
                               std::string_view symbol) {
  std::string start = absl::StrCat("banned symbol ", symbol, " ");
  std::vector<std::string> about;
  for (const std::string &problem : problems) {
    if (problem.starts_with(start)) about.push_back(problem);
  }
  return about;
}

class BannedSymbolsTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(deny_text_,
                         ReadFileToString(RequiredVariable("DENY_LIST")));
    ASSERT_OK_AND_ASSIGN(deny_list_, ParseDenyList(deny_text_));
  }

  // Judges the binary of $`name` with the objects of $`name`_OBJECTS.
  absl::StatusOr<SymbolReport> Check(std::string_view name,
                                     const DenyList &list) {
    ASSIGN_OR_RETURN(
        std::string manifest,
        ReadFileToString(RequiredVariable(absl::StrCat(name, "_OBJECTS"))));
    return CheckBannedSymbols(runner_, tools_, RequiredVariable(name),
                              SplitList(manifest, '\n'), list);
  }

  // Judges the fixture with the tree's deny list and `line`.
  absl::StatusOr<SymbolReport> CheckFixture(std::string_view line) {
    ASSIGN_OR_RETURN(DenyList list,
                     ParseDenyList(absl::StrCat(deny_text_, "\n", line)));
    return Check("FIXTURE", list);
  }

  ProcessRunner runner_{""};
  ObjectTools tools_ = {.nm = RequiredVariable("NM"),
                        .objdump = RequiredVariable("OBJDUMP"),
                        .readobj = RequiredVariable("READOBJ")};
  std::string deny_text_;
  DenyList deny_list_;
};

TEST_F(BannedSymbolsTest, TheShippedBinaryReferencesNoneAndEveryLineIsUsed) {
  ASSERT_OK_AND_ASSIGN(SymbolReport report, Check("BINARY", deny_list_));
  EXPECT_THAT(report.problems, IsEmpty());
  for (size_t i = 0; i < deny_list_.allows.size(); ++i) {
    // A line that covers nothing would let a later reference pass.
    const AllowLine &line = deny_list_.allows[i];
    EXPECT_TRUE(report.used.contains(i))
        << "allow " << line.origin << " " << line.symbol
        << (line.via.has_value() ? absl::StrCat(" via ", *line.via) : "")
        << " covers nothing; fix: delete it from tools/banned_symbols.txt";
  }
}

TEST_F(BannedSymbolsTest, EveryReadOfTheEnvironmentIsAnApprovedSetting) {
  ASSERT_OK_AND_ASSIGN(std::string settings,
                       ReadFileToString(RequiredVariable("SETTINGS")));
  EXPECT_THAT(SettingsProblems(deny_list_, settings), IsEmpty());
}

TEST_F(BannedSymbolsTest, EveryLinkInputThatIsNotScannedIsInAClass) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> inputs,
      UnscannedInputs(runner_, tools_, RequiredVariable("BINARY"),
                      SplitList(RequiredVariable("ARCHIVES"), ' ')));
  EXPECT_THAT(InputProblems(inputs, deny_list_), IsEmpty());
  // libunwind reads LIBUNWIND_PRINT_* with getenv: the deny list names it.
  EXPECT_THAT(inputs, Contains(EndsWith("/libunwind.a")));
  EXPECT_THAT(inputs, Contains("needed:libc.so.6"));
}

TEST_F(BannedSymbolsTest, AReferenceIsRefusedWithItsRuleAndItsFix) {
  ASSERT_OK_AND_ASSIGN(SymbolReport report, CheckFixture(""));
  EXPECT_THAT(
      About(report.problems, "realpath"),
      ElementsAre(
          AllOf(StartsWith("banned symbol realpath referenced by tools/_objs/"),
                EndsWith(absl::StrCat(": no paths after startup", kFix)))));
  EXPECT_THAT(About(report.problems, "sleep"),
              ElementsAre(HasSubstr("no timers")));
  // Defined by the binary, and referenced by no object.
  EXPECT_THAT(
      About(report.problems, "nftw64"),
      ElementsAre(absl::StrCat(
          "banned symbol nftw64 is in the linked binary but no scanned object "
          "references it (pulled in by the C or C++ runtime): no paths after "
          "startup",
          kFix)));
}

TEST_F(BannedSymbolsTest, AnEmptyListRefusesNothing) {
  ASSERT_OK_AND_ASSIGN(SymbolReport report, Check("FIXTURE", {}));
  EXPECT_THAT(report.problems, IsEmpty());
}

TEST_F(BannedSymbolsTest, AnAllowLineCoversItsOriginAndSymbolOnly) {
  ASSERT_OK_AND_ASSIGN(SymbolReport report,
                       CheckFixture("allow tools/_objs/* realpath | test"));
  EXPECT_THAT(About(report.problems, "realpath"), IsEmpty());
  EXPECT_THAT(About(report.problems, "sleep"), SizeIs(1));
  EXPECT_THAT(report.used, Contains(deny_list_.allows.size()));
  ASSERT_OK_AND_ASSIGN(report, CheckFixture("allow nowhere/* realpath | test"));
  EXPECT_THAT(About(report.problems, "realpath"), SizeIs(1));
  EXPECT_THAT(report.used, Not(Contains(deny_list_.allows.size())));
}

TEST_F(BannedSymbolsTest, WhatNoObjectReferencesIsTheRuntimes) {
  ASSERT_OK_AND_ASSIGN(SymbolReport report,
                       CheckFixture("allow <runtime> nftw64 | test"));
  EXPECT_THAT(About(report.problems, "nftw64"), IsEmpty());
  // Nothing references it, so there is no function for a `via` to match.
  ASSERT_OK_AND_ASSIGN(report,
                       CheckFixture("allow <runtime> nftw64 via * | test"));
  EXPECT_THAT(About(report.problems, "nftw64"), SizeIs(1));
}

TEST_F(BannedSymbolsTest, AViaLineCoversTheFunctionsItNamesOnly) {
  // The fixture's main calls sleep.
  ASSERT_OK_AND_ASSIGN(SymbolReport report,
                       CheckFixture("allow tools/* sleep via main | test"));
  EXPECT_THAT(About(report.problems, "sleep"), IsEmpty());
  EXPECT_THAT(report.used, Contains(deny_list_.allows.size()));
  ASSERT_OK_AND_ASSIGN(report,
                       CheckFixture("allow tools/* sleep via Other* | test"));
  EXPECT_THAT(About(report.problems, "sleep"),
              ElementsAre(HasSubstr(" in main:")));
  EXPECT_THAT(report.used, Not(Contains(deny_list_.allows.size())));
}

TEST_F(BannedSymbolsTest, AViaLineDoesNotCoverAReferenceFromData) {
  // Only a variable refers to usleep; main and a variable refer to alarm.
  for (std::string_view symbol : {"usleep", "alarm"}) {
    ASSERT_OK_AND_ASSIGN(
        SymbolReport report,
        CheckFixture(absl::StrCat("allow tools/* ", symbol, " via * | test")));
    EXPECT_THAT(About(report.problems, symbol),
                ElementsAre(HasSubstr(" from data (")));
  }
}

TEST_F(BannedSymbolsTest, TheExitLineNamesOneFunctionAndNoLongerName) {
  // The one intentional crash (dcfs/as_caller.cc).
  std::vector<std::string> functions;
  for (const AllowLine &line : deny_list_.allows) {
    if (line.symbol != "_ZN4dcfs8syscalls5_ExitEi") continue;
    if (line.via.has_value()) functions.push_back(*line.via);
  }
  ASSERT_THAT(functions, SizeIs(1));
  auto matches = [&](std::string_view name) {
    return GlobMatches(
        functions.front(),
        absl::StrCat("_ZN4dcfs12_GLOBAL__N_1", name, "ERKN4absl6StatusE"));
  };
  EXPECT_TRUE(matches("32ExitAfterFailedCredentialRestore"));
  EXPECT_FALSE(matches("37ExitAfterFailedCredentialRestoreLater"));
  EXPECT_FALSE(matches("38PreExitAfterFailedCredentialRestore"));
}

TEST_F(BannedSymbolsTest, AToolThatFailsIsAnError) {
  EXPECT_THAT(CheckBannedSymbols(runner_, tools_, "no/such/binary", {}, {}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit ")));
}

// The problems of the deny list `deny` with the settings `settings`.
absl::StatusOr<std::vector<std::string>> Problems(std::string_view deny,
                                                  std::string_view settings) {
  ASSIGN_OR_RETURN(DenyList list, ParseDenyList(deny));
  return SettingsProblems(list, settings);
}

TEST(SettingsProblemsTest, AReadOfTheEnvironmentNamesRowsThatAreThere) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> problems,
      Problems("allow a/* getenv | rows: env A; env KNOB -- reads them\n"
               "allow b/* environ | reads a thing\n"
               "allow c/* getenv | rows: ; -- reads a thing\n"
               "allow d/* getenv | rows: flag f -- is no variable\n"
               "allow e/* realpath | not of the environment\n",
               "env A | russ | x\nflag f | russ | x\n#env KNOB\n"));
  EXPECT_THAT(
      problems,
      ElementsAre(
          AllOf(StartsWith("allow a/* getenv names `env KNOB`"),
                HasSubstr("has no row for; fix: ask russ")),
          AllOf(StartsWith("allow b/* environ names no approved row"),
                HasSubstr("fix: start its reason with `rows: env NAME;")),
          StartsWith("allow c/* getenv names no approved row"),
          StartsWith("allow d/* getenv names `flag f`")));
}

TEST(SettingsProblemsTest, WhatMatchesIsAccepted) {
  // `env B` has no reader here: it may be in the source only.
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> problems,
      Problems("allow a/* getenv | rows: env A; env * lib/b.cc -- x\n"
               "allow c/* getenv | rows: env A -- also\n"
               "allow d/* environ | pass-through to a child's exec (russ, "
               "2026-12-22) -- execve gets it\n"
               "input glibc needed:libc.so.* | glibc\n",
               "env A | russ | x\nenv B | russ | y\n"
               "env * lib/b.cc | russ | z\nclass glibc | russ | x\n"));
  EXPECT_THAT(problems, IsEmpty());
}

TEST(SettingsProblemsTest, AnInputsClassNeedsItsRow) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> problems,
      Problems("input llvm_runtime a/libunwind.a | the unwinder\n"
               "input llvm_runtime a/libc++.a | the library\n",
               "class glibc | russ | x\n"));
  EXPECT_THAT(problems,
              ElementsAre(AllOf(
                  StartsWith("input class llvm_runtime has no class row"),
                  HasSubstr("fix: add `class llvm_runtime | russ, DATE"))));
}

TEST(InputProblemsTest, AnInputWithoutALineAndALineWithoutAnInput) {
  ASSERT_OK_AND_ASSIGN(
      DenyList list,
      ParseDenyList("input llvm_runtime tc/lib/libunwind.a | the unwinder\n"
                    "input glibc needed:libc.so.* | glibc\n"));
  EXPECT_THAT(InputProblems({{"tc/lib/libunwind.a", "needed:libc.so.6"}}, list),
              IsEmpty());
  EXPECT_THAT(
      InputProblems({{"tc/lib/libfake.a", "needed:libc.so.6"}}, list),
      ElementsAre(
          StartsWith("tc/lib/libfake.a is linked and in no class; fix: "),
          StartsWith("input line tc/lib/libunwind.a matches nothing")));
}

TEST(ParseDenyListTest, AMalformedLineIsAnError) {
  EXPECT_THAT(ParseDenyList("# a comment\n\nban x | y # another\n"), IsOk());
  for (std::string_view line :
       {"ban realpath", "ban realpath |", "| why", "ban a b | why",
        "allow realpath | why", "x | y", "allow a b via | why",
        "allow a b c d | why", "input a | why", "input a b c | why",
        "input a b"}) {
    EXPECT_THAT(ParseDenyList(line),
                StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(line)));
  }
}

}  // namespace
}  // namespace dcfs
