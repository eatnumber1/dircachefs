// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The inventory of clang-tidy's checks ($INVENTORY) against the pinned
// clang-tidy ($CLANG_TIDY) and .clang-tidy ($CONFIG). It is a Markdown table
// with a row for every check, `| `check` | state | reason |`, whose state is
//
// - `enabled`: .clang-tidy names the check itself,
// - `enabled by glob`: only a wildcard of .clang-tidy turns it on,
// - `to enable, N findings`: right for dcfs, off until N findings are fixed,
// - `off`: not right for dcfs, and the reason says why.
//
// The known-bad tables are in testdata/clang_tidy_inventory.
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

using Checks = absl::btree_set<std::string>;

// The names `clang-tidy --list-checks` printed, each on an indented line.
Checks ListedChecks(std::string_view listing) {
  static const absl::NoDestructor<RE2> kLine(
      R"(\s+([a-z][a-z0-9]*-[A-Za-z0-9.-]+))");
  Checks checks;
  for (std::string_view line : absl::StrSplit(listing, '\n')) {
    std::string check;
    if (RE2::FullMatch(line, *kLine, &check)) checks.insert(check);
  }
  return checks;
}

// The checks the text of a .clang-tidy enables by their own name.
absl::StatusOr<Checks> NamedChecks(std::string_view config) {
  static const absl::NoDestructor<RE2> kChecks(
      R"((?ms)^Checks:\s*(?:>-?\s*)?'?(.*?)'?\s*^\w)");
  static const absl::NoDestructor<RE2> kName(
      R"([a-z][a-z0-9]*-[A-Za-z0-9.-]+)");
  std::string value;
  if (!RE2::PartialMatch(config, *kChecks, &value)) {
    return InvalidArgumentErrorBuilder() << ".clang-tidy has no Checks";
  }
  Checks checks;
  for (std::string_view entry :
       absl::StrSplit(value, absl::ByAnyChar(", \t\r\n"))) {
    if (RE2::FullMatch(entry, *kName)) checks.emplace(entry);
  }
  return checks;
}

// What clang-tidy and .clang-tidy say.
struct Truth {
  // Every check of the binary.
  Checks all;
  // Those .clang-tidy turns on, and those it names itself.
  Checks enabled;
  Checks named;
};

struct Row {
  std::string check;
  std::string state;
  std::string reason;
};

// What is wrong with a row whose check exists; empty if nothing is.
std::string ProblemOf(const Row &row, const Truth &truth) {
  static const absl::NoDestructor<RE2> kToEnable(R"(to enable, \d+ findings?)");
  bool enabled = truth.enabled.contains(row.check);
  bool named = truth.named.contains(row.check);
  if (row.state == "enabled") {
    if (!enabled) return "is marked enabled but .clang-tidy does not enable it";
    return named ? "" : "is marked enabled but .clang-tidy does not name it";
  }
  if (row.state == "enabled by glob") {
    if (!enabled) return "is marked enabled by glob but it is not enabled";
    return named ? "is marked enabled by glob but .clang-tidy names it" : "";
  }
  if (row.state != "off" && row.state != "to enable" &&
      !RE2::FullMatch(row.state, *kToEnable)) {
    return absl::StrCat("has the state '", row.state,
                        "', which is none of: enabled, enabled by glob, "
                        "to enable, N findings, off");
  }
  if (row.state == "off" && row.reason.empty()) return "is off with no reason";
  return enabled ? absl::StrCat("is marked ", row.state,
                                " but .clang-tidy enables it")
                 : "";
}

// Where the table and `truth` disagree, one line each.
std::vector<std::string> Problems(std::string_view table, const Truth &truth) {
  static const absl::NoDestructor<RE2> kRow(
      R"(\|\s*`([^`]+)`\s*\|([^|]*)\|([^|]*)\|\s*)");
  std::vector<std::string> problems;
  Checks seen;
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    Row row;
    if (!RE2::FullMatch(line, *kRow, &row.check, &row.state, &row.reason)) {
      continue;
    }
    absl::StripAsciiWhitespace(&row.state);
    absl::StripAsciiWhitespace(&row.reason);
    if (!seen.insert(row.check).second) {
      problems.push_back(absl::StrCat(row.check, " has more than one row"));
    }
    if (!truth.all.contains(row.check)) {
      problems.push_back(absl::StrCat(
          row.check,
          " is in the table but the pinned clang-tidy lists no such check"));
      continue;
    }
    std::string problem = ProblemOf(row, truth);
    if (!problem.empty()) {
      problems.push_back(absl::StrCat(row.check, " ", problem));
    }
  }
  for (const std::string &check : truth.all) {
    if (!seen.contains(check)) {
      problems.push_back(absl::StrCat(
          check,
          " is a check of the pinned clang-tidy with no row in the table"));
    }
  }
  return problems;
}

// The checks the pinned clang-tidy lists with `arguments`.
absl::StatusOr<Checks> PinnedChecks(std::vector<std::string> arguments) {
  arguments.insert(arguments.begin(), "--list-checks");
  ASSIGN_OR_RETURN(ScriptOutcome outcome,
                   RunScript(ScriptPathFromEnv("CLANG_TIDY"), arguments));
  if (outcome.exit_code != 0) {
    return InternalErrorBuilder() << "clang-tidy: " << outcome.output;
  }
  return ListedChecks(outcome.output);
}

TEST(ClangTidyInventoryTest, TheTableAgreesWithThePinnedClangTidy) {
  ASSERT_OK_AND_ASSIGN(std::string config,
                       ScriptReadFile(ScriptPathFromEnv("CONFIG")));
  ASSERT_OK_AND_ASSIGN(std::string table,
                       ScriptReadFile(ScriptPathFromEnv("INVENTORY")));
  Truth truth;
  ASSERT_OK_AND_ASSIGN(truth.all, PinnedChecks({"-checks=*", "--config={}"}));
  ASSERT_OK_AND_ASSIGN(
      truth.enabled, PinnedChecks({absl::StrCat("--config-file=",
                                                ScriptPathFromEnv("CONFIG"))}));
  ASSERT_OK_AND_ASSIGN(truth.named, NamedChecks(config));
  ASSERT_THAT(truth.enabled, Not(IsEmpty()));
  std::vector<std::string> problems = Problems(table, truth);
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
}

class FixtureTest : public testing::Test {
 protected:
  void SetUp() override {
    truth_ = {.all = ListedChecks(Fixture("checks.txt")),
              .enabled = ListedChecks(Fixture("enabled.txt")),
              .named = {}};
    ASSERT_OK_AND_ASSIGN(truth_.named,
                         NamedChecks(Fixture("tidy_config.yaml")));
  }

  static std::string Fixture(std::string_view name) {
    absl::StatusOr<std::string> text = ScriptReadFile(
        absl::StrCat("tools/testdata/clang_tidy_inventory/", name));
    EXPECT_THAT(text, absl_testing::IsOk());
    return *text;
  }

  Truth truth_;
};

TEST_F(FixtureTest, ATableThatAgreesIsAccepted) {
  EXPECT_THAT(Problems(Fixture("good.md"), truth_), IsEmpty());
}

TEST_F(FixtureTest, ACheckToEnableIsAcceptedWhileItIsOff) {
  EXPECT_THAT(Problems(Fixture("to_enable.md"), truth_),
              ElementsAre("abseil-string-find-startswith is marked to enable, "
                          "3 findings but .clang-tidy enables it"));
  truth_.enabled.erase("abseil-string-find-startswith");
  EXPECT_THAT(Problems(Fixture("to_enable.md"), truth_), IsEmpty());
}

TEST_F(FixtureTest, ACheckWithNoRowIsAProblem) {
  EXPECT_THAT(Problems(Fixture("missing_check.md"), truth_),
              ElementsAre("bugprone-use-after-move is a check of the pinned "
                          "clang-tidy with no row in the table"));
}

TEST_F(FixtureTest, ARowOfNoCheckIsAProblem) {
  EXPECT_THAT(Problems(Fixture("extra_row.md"), truth_),
              ElementsAre("google-no-such-check is in the table but the pinned "
                          "clang-tidy lists no such check"));
}

TEST_F(FixtureTest, AnOffCheckWithNoReasonIsAProblem) {
  EXPECT_THAT(Problems(Fixture("off_without_reason.md"), truth_),
              ElementsAre("objc-assert-equals is off with no reason"));
}

TEST_F(FixtureTest, AStateThatDisagreesWithTheConfigIsAProblem) {
  EXPECT_THAT(Problems(Fixture("wrong_state.md"), truth_),
              ElementsAre("abseil-string-find-startswith is marked enabled "
                          "but .clang-tidy does not name it",
                          "bugprone-use-after-move is marked enabled but "
                          ".clang-tidy does not name it"));
}

TEST_F(FixtureTest, AnUnknownStateIsAProblem) {
  EXPECT_THAT(Problems(Fixture("unknown_state.md"), truth_),
              ElementsAre(HasSubstr("has the state 'maybe'")));
}

TEST(ProblemsTest, EveryDisagreementOfARow) {
  Truth truth = {.all = {"a-on", "a-off", "a-named"},
                 .enabled = {"a-on", "a-named"},
                 .named = {"a-named"}};
  EXPECT_THAT(Problems("| `a-named` | enabled | |\n"
                       "| `a-on` | off | No. |\n"
                       "| `a-off` | enabled | |\n"
                       "| `a-off` | enabled by glob | |\n",
                       truth),
              ElementsAre("a-on is marked off but .clang-tidy enables it",
                          "a-off is marked enabled but .clang-tidy does not "
                          "enable it",
                          "a-off has more than one row",
                          "a-off is marked enabled by glob but it is not "
                          "enabled"));
  EXPECT_THAT(Problems("| `a-named` | enabled by glob | |\n"
                       "| `a-on` | enabled by glob | |\n"
                       "| `a-off` | to enable, 1 finding | |\n",
                       truth),
              ElementsAre("a-named is marked enabled by glob but .clang-tidy "
                          "names it"));
}

TEST(NamedChecksTest, WildcardsAndRemovedChecksAreNotNamed) {
  ASSERT_OK_AND_ASSIGN(
      Checks checks,
      NamedChecks("Checks: >\n  -*,\n  bugprone-*,\n  -bugprone-a,\n"
                  "  misc-b,misc-c\nWarningsAsErrors: '*'\n"));
  EXPECT_THAT(checks, ElementsAre("misc-b", "misc-c"));
  EXPECT_THAT(NamedChecks("WarningsAsErrors: '*'\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs
