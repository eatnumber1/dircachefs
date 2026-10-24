// SPDX-License-Identifier: MIT
// Tests of the russ-gated files check (tools/gated_files.h) and its command
// (tools/gated_files_cli.h) over a scripted git: the histories in
// tools/testdata/gated_files/ are the check's self-check (known-bad ones it
// must refuse, good ones it must accept).
#include "tools/gated_files.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/gated_files_cli.h"
#include "tools/test_first.h"

namespace dcfs::gated_files {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::dcfs::test_first::CommandResult;
using ::dcfs::test_first::CommandRunner;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr char kFixtures[] = "/test/data/testdata/gated_files";
constexpr char kList[] =
    "tools/approved_macros.txt | rule-macros-discouraged\n"
    "dcfs/coverage_baseline.txt | rule-never-lower-coverage\n";

struct Commit {
  std::string message;
  std::vector<std::string> files;
};

// A scripted repository: the commits in order, the text of the gated list at
// the last commit of the range (none: the file is absent there), and which
// commits are the range's first and last (default: the first and the last
// there are).
struct History {
  std::vector<Commit> commits;
  std::optional<std::string> list = kList;
  size_t first = 0;
  std::optional<size_t> last;

  size_t Last() const { return last.value_or(commits.size() - 1); }
};

// Answers the git commands of the check for `history`; any other command is an
// error, so a change in what the check runs shows up as a failing test.
class HistoryRunner : public CommandRunner {
 public:
  explicit HistoryRunner(const History &history) {
    const size_t first = history.first;
    const size_t last = history.Last();
    answers_["git rev-parse --verify FIRST^{commit}"] = Ok(Id(first));
    answers_["git rev-parse --verify LAST^{commit}"] = Ok(Id(last));
    answers_[absl::StrCat("git merge-base --is-ancestor ", Id(first), " ",
                          Id(last))] = {.exit_code = first <= last ? 0 : 1};
    std::vector<std::string> ids;
    for (size_t i = first + 1; i <= last; ++i) ids.push_back(Id(i));
    answers_[absl::StrCat("git rev-list --reverse ", Id(last), " --not ",
                          Id(first))] = Ok(absl::StrJoin(ids, "\n"));
    answers_[absl::StrCat("git show ", Id(last), ":", kGatedList)] =
        history.list ? Ok(*history.list)
                     : CommandResult{.exit_code = test_first::kGitFatal};
    for (size_t i = 0; i < history.commits.size(); ++i) {
      answers_[absl::StrCat(
          "git diff-tree --no-commit-id --name-only -r "
          "--no-renames --root -m ",
          Id(i))] = Ok(absl::StrJoin(history.commits[i].files, "\n"));
      answers_[absl::StrCat("git log -n 1 --format=%B ", Id(i))] =
          Ok(history.commits[i].message);
    }
  }

  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    const std::string line = absl::StrJoin(argv, " ");
    calls.push_back(line);
    const auto answer = answers_.find(line);
    if (answer == answers_.end()) {
      return InternalErrorBuilder() << "unscripted command: " << line;
    }
    return answer->second;
  }

  static std::string Id(size_t index) { return absl::StrCat("c", index); }

  std::vector<std::string> calls;

 private:
  static CommandResult Ok(const std::string &output) {
    return {.output = absl::StrCat(output, "\n")};
  }

  absl::flat_hash_map<std::string, CommandResult> answers_;
};

Commit Touching(std::string path, std::string message = "a commit") {
  return {.message = std::move(message), .files = {std::move(path)}};
}

absl::StatusOr<Report> CheckOf(const History &history) {
  HistoryRunner runner(history);
  return CheckRange(runner, {.first = "FIRST", .last = "LAST"});
}

constexpr char kMacrosApproved[] =
    "a commit\n\n"
    "Russ-approved: tools/approved_macros.txt (russ, 2026-10-19: \"ok\")\n";

// ---- the list of gated files --------------------------------------------

TEST(ParseGatedListTest, ReadsPathsAndTheirRulesSkippingCommentsAndBlanks) {
  ASSERT_OK_AND_ASSIGN(std::vector<GatedFile> files,
                       ParseGatedList("# a comment\n"
                                      "\n"
                                      "a/b.txt | rule-b\n"
                                      "c.txt | rule-c, russ's words\n"));
  EXPECT_THAT(
      files,
      ElementsAre(AllOf(Field(&GatedFile::path, "a/b.txt"),
                        Field(&GatedFile::rule, "rule-b")),
                  AllOf(Field(&GatedFile::path, "c.txt"),
                        Field(&GatedFile::rule, "rule-c, russ's words"))));
}

TEST(ParseGatedListTest, ALineWithoutARuleIsAnErrorNamingTheLine) {
  EXPECT_THAT(
      ParseGatedList("a.txt | rule-a\nb.txt\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("line 2: b.txt")));
  EXPECT_THAT(
      ParseGatedList("a.txt | \n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("line 1")));
}

TEST(ParseGatedListTest, ADuplicatePathIsAnError) {
  EXPECT_THAT(
      ParseGatedList("a.txt | rule-a\na.txt | rule-b\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("a.txt twice")));
}

// ---- the approval line --------------------------------------------------

TEST(ReadApprovalsTest, ReadsTheFileTheDateAndTheQuotedWords) {
  const Approvals found = ReadApprovals(
      "25.58: allow FOO\n\nbody text\n"
      "Russ-approved: tools/approved_macros.txt (russ, 2026-10-19: \"ok\")\n"
      "Co-Authored-By: X <x@example.com>\n");
  EXPECT_THAT(found.malformed, IsEmpty());
  ASSERT_THAT(found.found, SizeIs(1));
  EXPECT_EQ(found.found[0].path, "tools/approved_macros.txt");
  EXPECT_EQ(found.found[0].date, "2026-10-19");
  EXPECT_EQ(found.found[0].quote, "ok");
}

TEST(ReadApprovalsTest, AQuoteMayHoldQuotesAndParentheses) {
  const Approvals found = ReadApprovals(
      "Russ-approved: a.txt (russ, 2026-10-11: \"Only \"ever\" (ever) "
      "up.\")\n");
  EXPECT_THAT(found.malformed, IsEmpty());
  ASSERT_THAT(found.found, SizeIs(1));
  EXPECT_EQ(found.found[0].quote, "Only \"ever\" (ever) up.");
}

TEST(ReadApprovalsTest, EveryLineOfAMessageIsRead) {
  const Approvals found = ReadApprovals(
      "Russ-approved: a.txt (russ, 2026-10-11: \"one\")\n"
      "Russ-approved: b.txt (russ, 2026-10-12: \"two\")");
  EXPECT_THAT(found.found, SizeIs(2));
}

TEST(ReadApprovalsTest, AMalformedLineIsReportedWholeAndApprovesNothing) {
  for (const std::string_view bad : {
           "Russ-approved: a.txt (russ, 2026-10-19: ok)",
           "Russ-approved: a.txt (russ, 2026-10-19: \"\")",
           "Russ-approved: a.txt (russ, 2026-10-19: \"  \")",
           "Russ-approved: a.txt (russ, 19-10-2026: \"ok\")",
           "Russ-approved: a.txt (russ, 2026-13-01: \"ok\")",
           "Russ-approved: a.txt (the agent, 2026-10-19: \"ok\")",
           "Russ-approved: (russ, 2026-10-19: \"ok\")",
           "Russ-approved: a.txt (russ, 2026-10-19: \"ok\") and more",
           "Russ-approved: a.txt",
       }) {
    const Approvals found = ReadApprovals(absl::StrCat("subject\n", bad, "\n"));
    EXPECT_THAT(found.found, IsEmpty()) << bad;
    EXPECT_THAT(found.malformed, ElementsAre(bad)) << bad;
  }
}

TEST(ReadApprovalsTest, OnlyALineThatStartsWithTheKeywordIsAnApproval) {
  const Approvals found = ReadApprovals(
      "> Russ-approved: a.txt (russ, 2026-10-19: \"ok\")\n"
      "  Russ-approved: a.txt (russ, 2026-10-19: \"ok\")\n"
      "russ-approved: a.txt (russ, 2026-10-19: \"ok\")\n"
      "see Russ-approved: a.txt\n");
  EXPECT_THAT(found.found, IsEmpty());
  EXPECT_THAT(found.malformed, IsEmpty());
}

// ---- the check ----------------------------------------------------------

TEST(CheckTest, ARangeThatTouchesNoGatedFileIsAccepted) {
  ASSERT_OK_AND_ASSIGN(
      Report report,
      CheckOf({.commits = {Touching("dcfs/a.cc"), Touching("dcfs/b.cc")}}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.reasons, IsEmpty());
  EXPECT_THAT(FormatReport(report), HasSubstr("gated-files: ACCEPTED"));
}

TEST(CheckTest, AGatedFileWithoutAnApprovalIsRefusedNamingFileAndCommit) {
  ASSERT_OK_AND_ASSIGN(
      Report report,
      CheckOf({.commits = {Touching("dcfs/a.cc"),
                           Touching("tools/approved_macros.txt")}}));
  EXPECT_FALSE(report.Accepted());
  ASSERT_THAT(report.reasons, SizeIs(1));
  EXPECT_THAT(report.reasons[0], HasSubstr("tools/approved_macros.txt"));
  EXPECT_THAT(report.reasons[0], HasSubstr("c1"));
  EXPECT_THAT(report.reasons[0], HasSubstr("no commit of the range approves"));
  EXPECT_THAT(FormatReport(report), HasSubstr("gated-files: REFUSED"));
}

TEST(CheckTest, TheFirstCommitOfTheRangeCountsAndSoDoesTheLast) {
  ASSERT_OK_AND_ASSIGN(
      Report report,
      CheckOf({.commits = {Touching("dcfs/coverage_baseline.txt"),
                           Touching("dcfs/a.cc"),
                           Touching("tools/approved_macros.txt")}}));
  EXPECT_THAT(report.reasons, SizeIs(2));
}

TEST(CheckTest, TheBaseBelowTheRangeIsNotChecked) {
  ASSERT_OK_AND_ASSIGN(
      Report report, CheckOf({.commits = {Touching("tools/approved_macros.txt"),
                                          Touching("dcfs/a.cc")},
                              .first = 1}));
  EXPECT_TRUE(report.Accepted());
}

TEST(CheckTest, AnApprovalInAnyCommitOfTheRangeCoversTheFile) {
  ASSERT_OK_AND_ASSIGN(
      Report report,
      CheckOf({.commits = {Touching("tools/approved_macros.txt"),
                           Touching("dcfs/a.cc", kMacrosApproved)}}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(FormatReport(report),
              HasSubstr("approved: tools/approved_macros.txt "
                        "(russ, 2026-10-19: \"ok\") in c1"));
}

TEST(CheckTest, AnApprovalCoversOnlyTheFileItNames) {
  ASSERT_OK_AND_ASSIGN(
      Report report, CheckOf({.commits = {Touching("dcfs/coverage_baseline.txt",
                                                   kMacrosApproved)}}));
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("dcfs/coverage_baseline.txt")));
}

TEST(CheckTest, AMalformedApprovalLineRefusesEvenWhenAnotherLineIsGood) {
  ASSERT_OK_AND_ASSIGN(
      Report report,
      CheckOf({.commits = {Touching(
                   "tools/approved_macros.txt",
                   absl::StrCat(
                       kMacrosApproved,
                       "Russ-approved: x.txt (russ, 2026-10-19: ok)\n"))}}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("malformed")));
  EXPECT_THAT(report.reasons[0], HasSubstr("x.txt (russ, 2026-10-19: ok)"));
}

TEST(CheckTest, TheListIsGatedWhateverItSays) {
  ASSERT_OK_AND_ASSIGN(
      Report report,
      CheckOf({.commits = {Touching(kGatedList)}, .list = kList}));
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr(kGatedList)));
}

TEST(CheckTest, TheListIsReadAtTheLastCommit) {
  HistoryRunner runner({.commits = {Touching("dcfs/a.cc")}});
  ASSERT_THAT(CheckRange(runner, {.first = "FIRST", .last = "LAST"}), IsOk());
  EXPECT_THAT(runner.calls, Contains("git show c0:tools/gated_files.txt"));
}

TEST(CheckTest, AMissingListIsNoVerdict) {
  EXPECT_THAT(
      CheckOf({.commits = {Touching("dcfs/a.cc")}, .list = std::nullopt}),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr(kGatedList)));
}

TEST(CheckTest, AnUnreadableListIsNoVerdict) {
  EXPECT_THAT(
      CheckOf({.commits = {Touching("dcfs/a.cc")}, .list = "no rule\n"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("line 1")));
}

TEST(CheckTest, AFirstCommitThatIsNotAnAncestorIsNoVerdict) {
  EXPECT_THAT(
      CheckOf(
          {.commits = {Touching("a"), Touching("b")}, .first = 1, .last = 0}),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("is not an ancestor")));
}

// ---- the self-check: scripted histories committed as fixtures -----------

struct Fixture {
  std::string name;
  bool expect_refused = false;
  bool has_expectation = false;      // an `expect:` line was read
  std::vector<std::string> reasons;  // substrings the report must hold
  std::string list;                  // the lines of the gated list
  History history;
};

// A `range:` value `A..B`: the 1-based numbers of the first and last commit.
absl::Status ReadRange(std::string_view value, History &history) {
  const std::vector<std::string_view> ends = absl::StrSplit(value, "..");
  size_t first = 0;
  size_t last = 0;
  if (ends.size() != 2 || !absl::SimpleAtoi(ends[0], &first) ||
      !absl::SimpleAtoi(ends[1], &last) || first == 0 || last == 0) {
    return InvalidArgumentErrorBuilder() << "range: " << value;
  }
  history.first = first - 1;
  history.last = last - 1;
  return absl::OkStatus();
}

absl::Status ApplyHeader(Fixture &fixture, std::string_view key,
                         std::string_view value) {
  if (key == "expect") {
    if (value != "refused" && value != "accepted") {
      return InvalidArgumentErrorBuilder()
             << "expect: " << value << " (refused or accepted)";
    }
    fixture.expect_refused = value == "refused";
    fixture.has_expectation = true;
  } else if (key == "reason") {
    fixture.reasons.emplace_back(value);
  } else if (key == "list") {
    absl::StrAppend(&fixture.list, value, "\n");
  } else if (key == "range") {
    return ReadRange(value, fixture.history);
  } else {
    return InvalidArgumentErrorBuilder() << "unknown key " << key;
  }
  return absl::OkStatus();
}

absl::Status ApplyLine(Fixture &fixture, std::string_view key,
                       std::string_view value) {
  std::vector<Commit> &commits = fixture.history.commits;
  if (key == "commit") {
    commits.emplace_back();
    return absl::OkStatus();
  }
  if (key != "file" && key != "message") {
    return ApplyHeader(fixture, key, value);
  }
  if (commits.empty()) {
    return InvalidArgumentErrorBuilder() << key << " before the first commit";
  }
  if (key == "file") {
    commits.back().files.emplace_back(value);
  } else {
    absl::StrAppend(&commits.back().message, value, "\n");
  }
  return absl::OkStatus();
}

// The fixture format: `key: value` lines; `commit:` opens a commit, whose
// `file:` and `message:` lines follow; `list:` adds a line to the gated list;
// `range: A..B` names the 1-based commits of the range (default: all).
absl::StatusOr<Fixture> ParseFixture(std::string name, std::string_view text) {
  Fixture fixture = {.name = std::move(name)};
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line[0] == '#') continue;
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) {
      return InvalidArgumentErrorBuilder() << fixture.name << ": " << line;
    }
    std::string_view value = line.substr(colon + 1);
    value.remove_prefix(value.empty() ? 0 : 1);
    RETURN_IF_ERROR(ApplyLine(fixture, line.substr(0, colon), value))
        << fixture.name << ": " << line;
  }
  if (!fixture.has_expectation) {
    return InvalidArgumentErrorBuilder() << fixture.name << ": no expect line";
  }
  fixture.history.list = fixture.list;
  return fixture;
}

TEST(FixturesTest, AMisspelledOrMissingExpectationIsAnError) {
  EXPECT_THAT(ParseFixture("typo", "expect: refuse\ncommit: a\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("expect: refuse")));
  EXPECT_THAT(ParseFixture("none", "commit: a\nfile: b\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("none: no expect line")));
  EXPECT_THAT(ParseFixture("good", "expect: accepted\ncommit: a\n"), IsOk());
}

TEST(FixturesTest, EveryScriptedHistoryGetsItsVerdict) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(kFixtures));
  int refused = 0;
  int accepted = 0;
  for (const std::string &name : names) {
    ASSERT_OK_AND_ASSIGN(
        std::string text,
        testonly::ReadFileToString(absl::StrCat(kFixtures, "/", name)));
    ASSERT_OK_AND_ASSIGN(Fixture fixture, ParseFixture(name, text));
    ASSERT_OK_AND_ASSIGN(Report report, CheckOf(fixture.history));
    const std::string text_report = FormatReport(report);
    EXPECT_EQ(report.Accepted(), !fixture.expect_refused) << name << "\n"
                                                          << text_report;
    for (const std::string &reason : fixture.reasons) {
      EXPECT_THAT(text_report, HasSubstr(reason)) << name;
    }
    ++(fixture.expect_refused ? refused : accepted);
  }
  // A gate that finds no fixtures would pass vacuously.
  EXPECT_GE(refused, 8);
  EXPECT_GE(accepted, 4);
}

// ---- the command --------------------------------------------------------

History Slice(std::string path) {
  return {.commits = {Touching(std::move(path))}};
}

TEST(RunToolTest, AnAcceptedRangeExitsZeroAndPrintsTheReport) {
  HistoryRunner runner(Slice("dcfs/a.cc"));
  const ToolResult result = RunTool({.first = "FIRST", .last = "LAST"}, runner);
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_THAT(result.out, HasSubstr("gated-files: ACCEPTED"));
  EXPECT_THAT(result.err, IsEmpty());
}

TEST(RunToolTest, ARefusedRangeExitsThreeNamingTheFile) {
  HistoryRunner runner(Slice("dcfs/coverage_baseline.txt"));
  const ToolResult result = RunTool({.first = "FIRST", .last = "LAST"}, runner);
  EXPECT_EQ(result.exit_code, 3);
  EXPECT_THAT(result.out, HasSubstr("gated-files: REFUSED"));
  EXPECT_THAT(result.out, HasSubstr("dcfs/coverage_baseline.txt"));
}

TEST(RunToolTest, ACheckThatCannotBeMadeExitsTwoAndSaysWhy) {
  HistoryRunner runner(
      {.commits = {Touching("dcfs/a.cc")}, .list = std::nullopt});
  const ToolResult result = RunTool({.first = "FIRST", .last = "LAST"}, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr(kGatedList));
  EXPECT_THAT(result.out, IsEmpty());
}

TEST(RunToolTest, MissingRevisionsAreAUsageErrorBeforeAnyCommandRuns) {
  HistoryRunner runner(Slice("dcfs/a.cc"));
  const ToolResult result = RunTool({.first = "FIRST"}, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("usage: gated_files_tool --first=REV"));
  EXPECT_THAT(runner.calls, IsEmpty());
}

TEST(RunToolTest, WorkspaceIsTheDirectoryTheCommandsRunIn) {
  ASSERT_OK_AND_ASSIGN(std::string dir,
                       syscalls::mkdtemp("/tmp/workspace.XXXXXX"));
  ASSERT_OK_AND_ASSIGN(std::string real, syscalls::realpath(dir));
  class CwdRunner : public HistoryRunner {
   public:
    using HistoryRunner::HistoryRunner;
    absl::StatusOr<CommandResult> Run(
        std::span<const std::string> argv) override {
      if (cwd.empty()) {
        ASSIGN_OR_RETURN(cwd, syscalls::getcwd());
      }
      return HistoryRunner::Run(argv);
    }
    std::string cwd;
  } runner(Slice("dcfs/a.cc"));
  EXPECT_EQ(
      RunTool({.first = "FIRST", .last = "LAST", .workspace = dir}, runner)
          .exit_code,
      0);
  EXPECT_EQ(runner.cwd, real);
  EXPECT_THAT(syscalls::chdir("/"), IsOk());
  testonly::RemoveAll(dir);
}

TEST(RunToolTest, AWorkspaceThatCannotBeEnteredExitsTwoWithoutRunning) {
  HistoryRunner runner(Slice("dcfs/a.cc"));
  const ToolResult result = RunTool(
      {.first = "FIRST", .last = "LAST", .workspace = "/nonexistent-workspace"},
      runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("/nonexistent-workspace"));
  EXPECT_THAT(runner.calls, IsEmpty());
}

}  // namespace
}  // namespace dcfs::gated_files
