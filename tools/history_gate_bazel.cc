// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Bazel of the self-check of the history gate (history_gate_test.cc). The
// kernel starts it for a script whose first line names it, as the scratch
// repository's `tools/bazel` does, and gives it the script's path before the
// arguments. The script's second line says which Bazel it is:

//   tests: it answers the gate's queries and `info`, and "runs" tests and
//     coverage. It logs each run to $TREE_LOG and to files beside it, and
//     ends as the variables FAKE_* and TREE_* say; each is described where
//     it is read.
//   builds: a `run --script_path=FILE` "builds" a tool: it copies the file of
//     the tool's name in $FAKE_TOOLS to out/bin in the working directory, and
//     writes the script that Bazel would. What a build is not asked for is
//     answered as by `tests`.
//   launch PROGRAM: the script that `builds` writes: it runs PROGRAM.

// WEXITSTATUS: misc-include-cleaner attributes the POSIX macros to this C
// header (docs/style.md, "A POSIX macro").
#include <fcntl.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro is defined here.
#include <stdlib.h>

#include <algorithm>
#include <cstddef>
// SIGKILL: misc-include-cleaner attributes it to this C header.
// NOLINTNEXTLINE(modernize-deprecated-headers): the name is defined here.
#include <signal.h>

#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "tools/script_test.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using Words = std::vector<std::string>;

constexpr std::string_view kQueryFile = "--query_file=";
constexpr std::string_view kEventsFile = "--build_event_json_file=";
constexpr std::string_view kTagFilters = "--test_tag_filters=";
constexpr std::string_view kLinesOfProofs =
    "//tools/parser_proof:reached_lines";
constexpr std::string_view kLocalFilter = "no-remote-exec";
// The exit of `bazel test` when no test is left to run.
constexpr int kNoTests = 4;
// The exit of the query that FAKE_TARGETS_FAIL_PACKAGE fails.
constexpr int kQueryFailed = 7;
constexpr mode_t kLogMode = 0644;      // rw-r--r--
constexpr mode_t kProgramMode = 0755;  // rwxr-xr-x

Words SplitWords(std::string_view text) {
  return absl::StrSplit(text, absl::ByAnyChar(" \n"), absl::SkipEmpty());
}

int Number(std::string_view text) {
  int number = 0;
  static_cast<void>(absl::SimpleAtoi(text, &number));
  return number;
}

// The words of the `n`-th `set(...)` of a query, from 1.
Words SetOf(std::string_view query, size_t n) {
  std::vector<std::string_view> parts = absl::StrSplit(query, "set(");
  return SplitWords(parts.at(n).substr(0, parts.at(n).find(')')));
}

// `KEY=VALUE KEY=VALUE ...`
absl::btree_map<std::string, std::string> Table(std::string_view text) {
  absl::btree_map<std::string, std::string> table;
  for (const std::string &entry : SplitWords(text)) {
    table.insert(absl::StrSplit(entry, absl::MaxSplits('=', 1)));
  }
  return table;
}

void Say(std::string_view line) { absl::FPrintF(stderr, "%s\n", line); }

void PrintLines(const Words &lines) {
  absl::PrintF("%s\n", absl::StrJoin(lines, "\n"));
}

// What the program at `path` ended with. It ends when this process does.
int ExitOf(std::string_view path, const Words &argv,
           std::string_view directory) {
  ProgramRun run = RunProgram(path, argv, Capture::kNothing,
                              {.directory = directory, .die_with_caller = true})
                       .value();
  return WEXITSTATUS(run.wait_status);
}

// What git prints. A git that fails prints nothing, which no test expects.
std::string Git(Words args) {
  args.insert(args.begin(), "git");
  std::string git = ResolveProgram("git", ScriptEnv("PATH")).value();
  ProgramRun run = RunProgram(git, args, Capture::kStdout).value();
  return std::string(absl::StripAsciiWhitespace(run.output));
}

// Empty if there is none.
std::string ReadFile(std::string_view path) {
  absl::StatusOr<std::string> text = ScriptReadFile(path);
  return text.ok() ? *text : "";
}

class FakeBazel {
 public:
  FakeBazel(std::string_view script, Words args)
      : script_(script), args_(std::move(args)) {}

  // Returns the exit code.
  absl::StatusOr<int> Run();

 private:
  // The part of a run's log files that $TREE_LOG names.
  static std::string LogPath(std::string_view suffix) {
    return absl::StrCat(ScriptEnv("TREE_LOG"), suffix);
  }
  static absl::Status Log(std::string_view suffix, std::string_view line) {
    return Append(LogPath(suffix), line);
  }
  static absl::Status Append(std::string_view path, std::string_view line);

  bool Has(std::string_view arg) const {
    return absl::c_linear_search(args_, arg);
  }
  // The value of the last option `name`, which ends in `=`; "" if none.
  std::string Option(std::string_view name) const;
  // The arguments after `--`.
  Words Targets() const {
    return {std::next(absl::c_find(args_, "--")), args_.end()};
  }
  std::string ArgsAfterCommand() const {
    return absl::StrJoin(args_.begin() + 1, args_.end(), " ");
  }

  absl::Status Vanish() const;
  void ReadQuery();
  absl::Status LogOwner() const;

  absl::StatusOr<int> Tests();
  absl::StatusOr<int> Info() const;
  static absl::StatusOr<int> LinesOfProofs();
  absl::StatusOr<int> Listing() const;
  static absl::Status Intrude();
  absl::StatusOr<int> Coverage() const;
  static absl::StatusOr<int> CoverageRun();

  absl::StatusOr<int> Query() const;
  absl::StatusOr<int> Analyzer() const;
  absl::StatusOr<int> OwnSources() const;
  absl::StatusOr<int> FilesOf() const;
  absl::StatusOr<int> Dependents() const;
  absl::StatusOr<int> TargetsOfPackage() const;

  absl::StatusOr<int> RunSet() const;
  std::string RunSetEvents() const;

  absl::StatusOr<int> Test() const;
  bool BuildFails() const;
  bool Selected(std::string_view label) const;
  Words Reported() const;
  void PrintVerdicts() const;
  void PrintFailures() const;
  void PrintPassed() const;
  int TestStatus() const;

  absl::StatusOr<int> Builds(std::string_view out);
  static absl::StatusOr<int> BuildsTests();
  absl::Status WriteScript(std::string_view name,
                           const std::string &binary) const;

  std::string script_;
  Words args_;  // the command first
  // What the query file holds, which stands in args_ where the option stood.
  std::string query_ = {};
};

// Whether the variable `variable` is set to `value`.
bool Names(std::string_view variable, std::string_view value) {
  std::string named = ScriptEnv(variable);
  return !named.empty() && named == value;
}

// With `hang`, writes this process's pid to the fifo $FIXTURE_FIFO and never
// ends: the signalled gate has to end it.
absl::Status HangIf(bool hang) {
  std::string fifo = ScriptEnv("FIXTURE_FIFO");
  std::string pid = absl::StrCat(syscalls::getpid(), "\n");
  absl::Status written = hang ? ScriptWriteFile(fifo, pid) : absl::OkStatus();
  if (hang) return syscalls::pause();
  return written;
}

// Hangs if the variable `name` is set.
absl::Status HangIfSet(std::string_view name) {
  return HangIf(!ScriptEnv(name).empty());
}

// Prints the variable `name`, if it is set, on standard error.
void SayVariable(std::string_view name) {
  if (std::string text = ScriptEnv(name); !text.empty()) Say(text);
}

// The exit code that the variable `name` holds, 0 if it is not set.
int Code(std::string_view name) {
  std::string code = ScriptEnv(name);
  return code.empty() ? 0 : Number(code);
}

absl::Status FakeBazel::Append(std::string_view path, std::string_view line) {
  // One write: two runs may log at once.
  FileDescriptor file =
      syscalls::open(path, O_WRONLY | O_CREAT | O_APPEND, kLogMode).value();
  return BackingWrite(file, line.data(), line.size()).status();
}

std::string FakeBazel::Option(std::string_view name) const {
  std::string value;
  for (std::string_view arg : args_) {
    if (absl::ConsumePrefix(&arg, name)) value = arg;
  }
  return value;
}

absl::StatusOr<int> FakeBazel::Run() {
  Words lines = absl::StrSplit(ReadFile(script_), '\n');
  std::string_view kind = lines.at(1);
  if (absl::ConsumePrefix(&kind, "launch ")) {
    args_.insert(args_.begin(), std::string(kind));
    return ExitOf(kind, args_, absl::StrCat(kind, ".runfiles/_main"));
  }
  ReadQuery();
  RETURN_IF_ERROR(Vanish());
  if (kind == "builds") return Builds(lines.at(2));
  return Tests();
}

// Once a run whose arguments hold $FAKE_VANISH_AFTER has begun, the gate finds
// no program at its next Bazel run.
absl::Status FakeBazel::Vanish() const {
  std::string after = ScriptEnv("FAKE_VANISH_AFTER");
  if (after.empty() || Has("--nobuild")) return absl::OkStatus();
  if (!absl::StrContains(absl::StrJoin(args_, " "), after)) {
    return absl::OkStatus();
  }
  return syscalls::unlink(script_);
}

void FakeBazel::ReadQuery() {
  for (std::string &arg : args_) {
    if (!absl::StartsWith(arg, kQueryFile)) continue;
    query_ = ReadFile(arg.substr(kQueryFile.size()));
    arg = query_;
  }
}

// The owner file of the gate's scratch directory (the script is in it), and
// the pid and start time of the process that runs this: the gate.
absl::Status FakeBazel::LogOwner() const {
  std::string owner(absl::StripAsciiWhitespace(ReadFile(
      absl::StrCat(script_.substr(0, script_.rfind('/')), "/gate.pid"))));
  pid_t parent = syscalls::getppid();
  std::string stat = ReadFile(absl::StrCat("/proc/", parent, "/stat"));
  // The fields after the name, which ends in the last parenthesis.
  constexpr size_t kStartTime = 19;
  std::string start =
      SplitWords(stat.substr(stat.rfind(')') + 1)).at(kStartTime);
  // Not of the process beside it that measures coverage: the test runs.
  return Log(args_.front() == "test" ? ".owner" : ".others",
             absl::StrCat(owner, " | ", parent, " ", start, "\n"));
}

absl::StatusOr<int> FakeBazel::Tests() {
  // Every run, a line of its arguments: the tests check that --local put
  // --config=local on each of them.
  RETURN_IF_ERROR(Log(".argv", absl::StrCat(absl::StrJoin(args_, " "), "\n")));
  RETURN_IF_ERROR(LogOwner());
  if (args_.front() == "info") return Info();
  if (absl::StartsWith(args_.front(), "--output_base=")) {
    args_.erase(args_.begin());
  }
  std::string_view command = args_.front();
  if (command == "query") return Query();
  if (command == "info") return Info();
  if (Has(kLinesOfProofs)) return LinesOfProofs();
  if (command == "coverage") {
    return Option(kEventsFile).empty() ? Coverage() : Listing();
  }
  // The gate asks for nothing else but `test`.
  if (Has("--nobuild")) return RunSet();
  RETURN_IF_ERROR(Intrude());
  return Test();
}

// `info bazel-bin`, where LinesOfProofs builds, or `info output_base`.
absl::StatusOr<int> FakeBazel::Info() const {
  RETURN_IF_ERROR(HangIfSet("FAKE_INFO_HANG"));
  if (int code = Code("FAKE_INFO_STATUS"); code != 0) return code;
  if (Has("bazel-bin")) {
    absl::PrintF("%s\n", LogPath(".bin"));
    return 0;
  }
  absl::PrintF("/the/default/base\n");
  return 0;
}

// The lines that proofs run: $FAKE_REACHED, none if it is not set.
absl::StatusOr<int> FakeBazel::LinesOfProofs() {
  RETURN_IF_ERROR(
      ScriptWriteFile(LogPath(".bin/tools/parser_proof/reached_lines.txt"),
                      ScriptEnv("FAKE_REACHED")));
  RETURN_IF_ERROR(HangIfSet("FAKE_PROOFS_HANG"));
  SayVariable("FAKE_PROOFS_OUT");
  return Code("FAKE_PROOFS_STATUS");
}

// Lines of the file that --build_event_json_file names.
std::string Configured(std::string_view label, std::string_view size,
                       const Words &tags) {
  std::string tag =
      tags.empty()
          ? ""
          : absl::StrCat(R"(,"tag":[")", absl::StrJoin(tags, "\",\""), "\"]");
  return absl::StrCat(R"({"id":{"targetConfigured":{"label":")", label,
                      R"("}},"configured":{"testSize":")",
                      absl::AsciiStrToUpper(size), "\"", tag, "}}\n");
}

std::string Skipped(std::string_view label) {
  return absl::StrCat(R"({"id":{"targetCompleted":{"label":")", label,
                      R"("}},"aborted":{"reason":"SKIPPED"}})", "\n");
}

constexpr std::string_view kLastEvents =
    "{\"id\":{\"buildFinished\":{}},\"finished\":{}}\n"
    "{\"id\":{\"buildMetrics\":{}},\"lastMessage\":true}\n";

// The listing of the tests of a coverage run (Gate::ListTests): the events of
// Bazel's analysis. $FAKE_INCOMPATIBLE: the targets it skips.
absl::StatusOr<int> FakeBazel::Listing() const {
  RETURN_IF_ERROR(Log(".listing", absl::StrCat(ArgsAfterCommand(), "\n")));
  RETURN_IF_ERROR(HangIfSet("FAKE_LISTING_HANG"));
  SayVariable("FAKE_LISTING_OUT");
  Words skipped = SplitWords(ScriptEnv("FAKE_INCOMPATIBLE"));
  std::string events;
  for (const std::string &label : Targets()) {
    absl::StrAppend(&events, Configured(label, "small", {}));
    if (absl::c_linear_search(skipped, label)) {
      absl::StrAppend(&events, Skipped(label));
    }
  }
  if (ScriptEnv("FAKE_LISTING_NOEVENTS").empty()) {
    RETURN_IF_ERROR(ScriptWriteFile(Option(kEventsFile),
                                    absl::StrCat(events, kLastEvents)));
  }
  return Code("FAKE_LISTING_STATUS");
}

// Somebody works in the checkout while the tests run: $FAKE_INTRUDER_FILE is a
// file they write, $FAKE_INTRUDER_COMMIT their own commit.
absl::Status FakeBazel::Intrude() {
  if (!ScriptEnv("FAKE_INTRUDER_COMMIT").empty()) {
    Git({"commit", "-q", "--allow-empty", "-m", "theirs"});
  }
  std::string file = ScriptEnv("FAKE_INTRUDER_FILE");
  return file.empty() ? absl::OkStatus() : Append(file, "theirs\n");
}

// `coverage`, or the analysis of the tree before it (--nobuild), which has its
// own log and its own variables, FAKE_ANALYSIS_*.
absl::StatusOr<int> FakeBazel::Coverage() const {
  bool analysis = Has("--nobuild");
  RETURN_IF_ERROR(Log(
      analysis ? ".analysis" : ".coverage",
      absl::StrCat(Git({"rev-parse", "HEAD"}), " ", ArgsAfterCommand(), "\n")));
  std::string prefix = analysis ? "FAKE_ANALYSIS_" : "FAKE_COVERAGE_";
  if (!analysis) {
    if (int code = CoverageRun().value(); code != 0) return code;
  }
  SayVariable(absl::StrCat(prefix, "OUT"));
  // It kills the process that runs it.
  if (!ScriptEnv(absl::StrCat(prefix, "KILL")).empty()) {
    RETURN_IF_ERROR(syscalls::kill(syscalls::getppid(), SIGKILL));
  }
  RETURN_IF_ERROR(HangIfSet(absl::StrCat(prefix, "HANG")));
  return Code(absl::StrCat(prefix, "STATUS"));
}

// Leaves what a run that measures coverage does: the link to coverage's own
// output path, which git ignores, unless $FAKE_COVERAGE_NOLINK; and with
// $FAKE_COVERAGE_REPORT a report there, whose one record says which run of the
// test it is (`once`: only the first run does), or itself if it is one. Returns
// $FAKE_COVERAGE_STATUS_2 for the second run.
absl::StatusOr<int> FakeBazel::CoverageRun() {
  std::string outputs = LogPath(".outputs/execroot/_main/bazel-out");
  if (ScriptEnv("FAKE_COVERAGE_NOLINK").empty()) {
    constexpr std::string_view kLink = "bazel-coverage-out";
    RETURN_IF_ERROR(Append(".git/info/exclude", "/bazel-*\n"));
    if (syscalls::readlink(kLink).ok()) {
      RETURN_IF_ERROR(syscalls::unlink(kLink));
    }
    // It makes the directory.
    RETURN_IF_ERROR(ScriptWriteFile(absl::StrCat(outputs, "/made"), ""));
    RETURN_IF_ERROR(syscalls::symlink(outputs, kLink));
  }
  auto runs = absl::c_count(ReadFile(LogPath(".coverage")), '\n');
  std::string report = ScriptEnv("FAKE_COVERAGE_REPORT");
  if (!report.empty() && (runs == 1 || report != "once")) {
    RETURN_IF_ERROR(ScriptWriteFile(
        absl::StrCat(outputs, "/_coverage/_coverage_report.dat"),
        report.starts_with("SF:") ? report
                                  : absl::StrCat("SF:run-", runs, "\n")));
  }
  return runs == 2 ? Code("FAKE_COVERAGE_STATUS_2") : 0;
}

// The tests that depend on the file `label`: $FAKE_RDEPS, `LABEL=TEST,TEST
// ...`, and $FAKE_RDEPS_MORE, so many tests besides, of every file.
absl::btree_set<std::string> TestsOf(std::string_view label) {
  absl::btree_set<std::string> tests =
      absl::StrSplit(Table(ScriptEnv("FAKE_RDEPS"))[std::string(label)], ',',
                     absl::SkipEmpty());
  for (int n = 0; n < Code("FAKE_RDEPS_MORE"); ++n) {
    tests.insert(
        absl::StrFormat("//tools:one_of_very_many_tests_%05d_test", n));
  }
  return tests;
}

// Answers a query by its shape, as the gate asks it.
absl::StatusOr<int> FakeBazel::Query() const {
  if (absl::StartsWith(query_, "let t = set(")) {
    // The tests of a set that CI's coverage run holds, all but
    // $FAKE_COVERAGE_DROPPED.
    Words dropped = SplitWords(ScriptEnv("FAKE_COVERAGE_DROPPED"));
    Words members = SetOf(query_, 1);
    std::erase_if(members, [&](const std::string &test) {
      return absl::c_linear_search(dropped, test);
    });
    PrintLines(members);
    return 0;
  }
  if (absl::StrContains(query_, "'llvm_static_analyzer'")) return Analyzer();
  if (absl::StartsWith(query_, "kind('source file', deps(")) {
    return OwnSources();
  }
  if (absl::StrContains(query_, " intersect deps(set(")) return FilesOf();
  if (absl::StrContains(query_, "rdeps(//..., ")) return Dependents();
  return TargetsOfPackage();
}

// The untagged dependents of the static analyzer (Gate::AnalyzerDependents).
// $FAKE_ANALYZER: the lines each round prints, `;` between rounds and `|`
// between lines (`cc_library rule //x:y|generated file //x:y.txt`), none after
// the last; $FAKE_ANALYZER_STATUS fails the round $FAKE_ANALYZER_FAILS (1).
absl::StatusOr<int> FakeBazel::Analyzer() const {
  RETURN_IF_ERROR(HangIfSet("FAKE_ANALYZER_HANG"));
  auto round =
      static_cast<size_t>(absl::c_count(ReadFile(LogPath(".analyzer")), '\n'));
  RETURN_IF_ERROR(Log(".analyzer", absl::StrCat(query_, "\n")));
  auto fails = static_cast<size_t>(std::max(Code("FAKE_ANALYZER_FAILS"), 1));
  if (int code = Code("FAKE_ANALYZER_STATUS");
      code != 0 && round + 1 == fails) {
    return code;
  }
  Words rounds = absl::StrSplit(ScriptEnv("FAKE_ANALYZER"), ';');
  if (round < rounds.size()) PrintLines(absl::StrSplit(rounds[round], '|'));
  return 0;
}

// The files a lost test names as its own (Gate::OwnSources), logged with the
// checkout's HEAD. $FAKE_OWN_SOURCES: `LABEL=FILE_LABEL,FILE_LABEL ...`.
absl::StatusOr<int> FakeBazel::OwnSources() const {
  std::string_view label = query_;
  label.remove_prefix(label.find("deps(") + std::string_view("deps(").size());
  label = label.substr(0, label.find(','));
  RETURN_IF_ERROR(Log(".ownsources", absl::StrCat(Git({"rev-parse", "HEAD"}),
                                                  " ", label, "\n")));
  if (int code = Code("FAKE_OWN_SOURCES_STATUS"); code != 0) return code;
  PrintLines(absl::StrSplit(
      Table(ScriptEnv("FAKE_OWN_SOURCES"))[std::string(label)], ','));
  return 0;
}

// Of a set of files, those a set of tests depends on (Gate::SelectToolTests).
absl::StatusOr<int> FakeBazel::FilesOf() const {
  RETURN_IF_ERROR(HangIfSet("FAKE_BACK_HANG"));
  if (int code = Code("FAKE_BACK_STATUS"); code != 0) return code;
  Words files = SetOf(query_, 1);
  Words asked = SetOf(query_, 2);
  std::erase_if(files, [&](const std::string &file) {
    absl::btree_set<std::string> tests = TestsOf(file);
    return absl::c_none_of(
        asked, [&](const std::string &test) { return tests.contains(test); });
  });
  PrintLines(files);
  return 0;
}

// The tests that depend on a set of files. The variables that end in _2 hold
// for the second query only. $FAKE_QUERY_STRAY: a file the query leaves in the
// checkout.
absl::StatusOr<int> FakeBazel::Dependents() const {
  RETURN_IF_ERROR(HangIfSet("FAKE_QUERY_HANG"));
  RETURN_IF_ERROR(Log(".rdeps", absl::StrCat(query_, "\n")));
  if (absl::c_count(ReadFile(LogPath(".rdeps")), '\n') == 2) {
    RETURN_IF_ERROR(HangIfSet("FAKE_QUERY_HANG_2"));
    if (int code = Code("FAKE_QUERY_STATUS_2"); code != 0) return code;
  }
  if (std::string stray = ScriptEnv("FAKE_QUERY_STRAY"); !stray.empty()) {
    RETURN_IF_ERROR(ScriptWriteFile(stray, "stray\n"));
  }
  if (int code = Code("FAKE_QUERY_STATUS"); code != 0) return code;
  absl::btree_set<std::string> tests;
  for (const std::string &file : SetOf(query_, 1)) tests.merge(TestsOf(file));
  PrintLines({tests.begin(), tests.end()});
  return 0;
}

// The targets of a package, `//PACKAGE:*`: its files in the tree, but
// $FAKE_UNDECLARED. $FAKE_TARGETS_FAIL_PACKAGE is the one package whose query
// fails, and $FAKE_TARGETS_HANG_PACKAGE the one whose query hangs.
absl::StatusOr<int> FakeBazel::TargetsOfPackage() const {
  std::string_view package = query_;
  package = absl::StripSuffix(absl::StripPrefix(package, "//"), ":*");
  RETURN_IF_ERROR(Log(".targets", absl::StrCat(query_, "\n")));
  RETURN_IF_ERROR(HangIf(Names("FAKE_TARGETS_HANG_PACKAGE", package)));
  if (Names("FAKE_TARGETS_FAIL_PACKAGE", package)) return kQueryFailed;
  RETURN_IF_ERROR(HangIfSet("FAKE_TARGETS_HANG"));
  if (int code = Code("FAKE_TARGETS_STATUS"); code != 0) return code;
  Words undeclared = SplitWords(ScriptEnv("FAKE_UNDECLARED"));
  std::string files =
      Git({"ls-files", package.empty() ? "." : std::string(package)});
  for (std::string_view file : absl::StrSplit(files, '\n', absl::SkipEmpty())) {
    absl::ConsumePrefix(&file, package);
    std::string label =
        absl::StrCat("//", package, ":", absl::StripPrefix(file, "/"));
    if (!absl::c_linear_search(undeclared, label)) {
      absl::PrintF("%s\n", label);
    }
  }
  return 0;
}

// The gate's listing of the tests AFTER runs, `test --nobuild`. A file
// `listing_strays` in the checkout: the listing leaves a file there; a file
// `listing_fails`: it fails there. $FAKE_RUNSET_LOCAL: it fails for the local
// part alone.
absl::StatusOr<int> FakeBazel::RunSet() const {
  RETURN_IF_ERROR(Log(".runset", absl::StrCat(Git({"rev-parse", "HEAD"}), " ",
                                              ArgsAfterCommand(), "\n")));
  RETURN_IF_ERROR(HangIfSet("FAKE_RUNSET_HANG"));
  if (std::string stray = ScriptEnv("FAKE_RUNSET_STRAY"); !stray.empty()) {
    RETURN_IF_ERROR(ScriptWriteFile(stray, "stray\n"));
  }
  if (ScriptReadFile("listing_strays").ok()) {
    RETURN_IF_ERROR(ScriptWriteFile("left_by_listing", ""));
  }
  SayVariable("FAKE_RUNSET_OUT");
  if (int code = Code("FAKE_RUNSET_STATUS"); code != 0) return code;
  bool local_fails = Option(kTagFilters) == kLocalFilter &&
                     !ScriptEnv("FAKE_RUNSET_LOCAL").empty();
  if (local_fails || ScriptReadFile("listing_fails").ok()) return 1;
  if (ScriptEnv("FAKE_RUNSET_NOFILE").empty()) {
    RETURN_IF_ERROR(ScriptWriteFile(Option(kEventsFile), RunSetEvents()));
  }
  Say("INFO: Build completed successfully, 0 total actions");
  Say("ERROR: Couldn't start the build. Unable to run tests");
  return 1;
}

// The events of the listing: the test filters in effect, of the checkout's
// rc_options.txt and then of the arguments; and the tests, of the checkout's
// run_set.txt (`LABEL SIZE TAG,TAG` a line; `!` skips the test), else //a:t and
// //a:u. $FAKE_RUNSET_CUT: the events have no end.
std::string FakeBazel::RunSetEvents() const {
  Words options = SplitWords(ReadFile("rc_options.txt"));
  options.insert(options.end(), args_.begin(), args_.end());
  absl::btree_map<std::string, std::string> filters;
  for (const std::string &option : options) {
    std::pair<std::string, std::string> parts = absl::StrSplit(
        absl::StripPrefix(option, "--"), absl::MaxSplits('=', 1));
    if (absl::StartsWith(parts.first, "test_") &&
        absl::EndsWith(parts.first, "_filters")) {
      filters[parts.first] = parts.second;
    }
  }
  std::string events = absl::StrCat(
      R"({"id":{"structuredCommandLine":{}},"structuredCommandLine":)",
      R"({"commandLineLabel":"canonical","sections":[{"sectionLabel":)",
      R"("command options","optionList":{"option":[)",
      absl::StrJoin(filters, ",",
                    [](std::string *absl_nonnull out, const auto &filter) {
                      absl::StrAppend(out, R"({"optionName":")", filter.first,
                                      R"(","optionValue":")", filter.second,
                                      "\"}");
                    }),
      "]}}]}}\n");
  std::string tests = ReadFile("run_set.txt");
  if (tests.empty()) tests = "//a:t\n//a:u\n";
  for (std::string_view line : absl::StrSplit(tests, '\n', absl::SkipEmpty())) {
    bool skipped = absl::ConsumePrefix(&line, "!");
    Words words = SplitWords(line);
    // Where the size and the tags are, if the line has them.
    constexpr size_t kTags = 2;
    std::string size = words.size() > 1 ? words[1] : "small";
    Words tags;
    if (words.size() > kTags) tags = absl::StrSplit(words[kTags], ',');
    absl::StrAppend(&events, Configured(words.front(), size, tags));
    if (skipped) absl::StrAppend(&events, Skipped(words.front()));
  }
  if (ScriptEnv("FAKE_RUNSET_CUT").empty()) {
    absl::StrAppend(&events, kLastEvents);
  }
  return events;
}

// `test`. The run that builds the tree and holds no test has a log of its own.
absl::StatusOr<int> FakeBazel::Test() const {
  // Bazel has no BuildBuddy key: $FAKE_NOKEY is the exit of the run.
  constexpr std::string_view kNoKey =
      "ERROR: PERMISSION_DENIED: Missing API key";
  if (int code = Code("FAKE_NOKEY"); code != 0) {
    Say(kNoKey);
    return code;
  }
  bool build_only = Option(kTagFilters) == "dcfs-no-test-has-this-tag";
  if (!build_only) RETURN_IF_ERROR(HangIfSet("FAKE_TEST_HANG"));
  RETURN_IF_ERROR(Log(
      build_only ? ".build" : "",
      absl::StrCat(Git({"rev-parse", "HEAD"}), " ",
                   Git({"rev-parse", "HEAD^{tree}"}), " '",
                   ScriptEnv("BAZEL_REAL"), "' ", ArgsAfterCommand(), "\n")));
  // The order of the stages: the first target of each run.
  Words targets = Targets();
  RETURN_IF_ERROR(Log(".order", absl::StrCat("bazel ", targets.front(), "\n")));
  bool build_failed = BuildFails();
  // $FAKE_BUILD_OUT, $FAKE_BUILD_NOKEY and $FAKE_BUILD_STATUS: what the build
  // of the whole tree prints and ends with.
  if (absl::c_linear_search(targets, "//...")) {
    SayVariable("FAKE_BUILD_OUT");
    if (!ScriptEnv("FAKE_BUILD_NOKEY").empty()) {
      Say(kNoKey);
      return 1;
    }
    if (int code = Code("FAKE_BUILD_STATUS"); code != 0) return code;
  }
  if (build_only) {
    Say("ERROR: No test targets were found, yet testing was requested");
    return build_failed ? 1 : kNoTests;
  }
  // What each run saw: its arguments and the labels it reported.
  Words reported = Reported();
  RETURN_IF_ERROR(
      Log(".env", absl::StrCat(ArgsAfterCommand(), " | ",
                               absl::StrJoin(reported, " "), "\n")));
  if (reported.empty()) return kNoTests;
  PrintVerdicts();
  PrintFailures();
  PrintPassed();
  int status = TestStatus();
  return build_failed ? 1 : status;
}

// Whether the build fails, as Bazel's does: for each .cc file of the checkout
// that says #error, if the run is given `//...`, and for those of tools/ if it
// is given `//tools/...`, as the tree checks are.
bool FakeBazel::BuildFails() const {
  Words targets = Targets();
  bool whole = absl::c_linear_search(targets, "//...");
  if (!whole && !absl::c_linear_search(targets, "//tools/...")) return false;
  bool failed = false;
  for (const std::string &file : SplitWords(Git({"ls-files", "*.cc"}))) {
    if ((!whole && !absl::StartsWith(file, "tools/")) ||
        !absl::StrContains(ReadFile(file), "#error")) {
      continue;
    }
    std::pair<std::string, std::string> parts =
        absl::StrSplit(absl::StripSuffix(file, ".cc"), absl::MaxSplits('/', 1));
    absl::FPrintF(stderr,
                  "ERROR: /w/%s/BUILD.bazel:1:11: Compiling %s failed: "
                  "(Exit 1): clang failed: error executing CppCompile command "
                  "(from cc_library rule target //%s:%s)\n",
                  parts.first, file, parts.first, parts.second);
    failed = true;
  }
  if (failed) Say("ERROR: Build did NOT complete successfully");
  return failed;
}

// Whether the run's tag filter leaves `label`: $FAKE_NRE are the labels tagged
// no-remote-exec. The filter of //tools leaves out none of the labels here.
bool FakeBazel::Selected(std::string_view label) const {
  std::string filter = Option(kTagFilters);
  if (filter.empty() || filter == "-external,-slow-build") return true;
  bool local = absl::c_linear_search(SplitWords(ScriptEnv("FAKE_NRE")), label);
  return local == (filter == kLocalFilter);
}

// The labels that the run reports: its own targets, and those of
// $TREE_PASSED and $TREE_FAIL.
Words FakeBazel::Reported() const {
  Words known = Targets();
  for (const std::string &entry : SplitWords(ScriptEnv("TREE_PASSED"))) {
    known.push_back(entry.substr(0, entry.find(',')));
  }
  for (std::string &label : SplitWords(ScriptEnv("TREE_FAIL"))) {
    known.push_back(std::move(label));
  }
  std::erase_if(known,
                [&](const std::string &label) { return !Selected(label); });
  return known;
}

// Bazel's line for each target of the run: PASSED, or FAILED if $FAKE_VERDICTS,
// `LABEL=FAILED ...`, has it. The gate asks for a line of the tests that passed
// too (--test_summary=short).
void FakeBazel::PrintVerdicts() const {
  absl::btree_map<std::string, std::string> verdicts =
      Table(ScriptEnv("FAKE_VERDICTS"));
  for (const std::string &target : Targets()) {
    if (!Selected(target)) continue;
    absl::FPrintF(stderr, "%-60s %s in 0.1s\n", target,
                  verdicts.contains(target) ? "FAILED" : "PASSED");
  }
}

// $TREE_FAIL: labels that fail, with the word $TREE_VERDICT (FAILED).
// $FAKE_TEST_LOG is the failing test's log, as --test_output=errors prints it,
// and $FAKE_INVOCATION the BuildBuddy link of the run.
void FakeBazel::PrintFailures() const {
  std::string verdict = ScriptEnv("TREE_VERDICT");
  std::string log = ScriptEnv("FAKE_TEST_LOG");
  for (const std::string &label : SplitWords(ScriptEnv("TREE_FAIL"))) {
    if (!Selected(label)) continue;
    absl::FPrintF(stderr, "%-60s %s in 0.1s\n", label,
                  verdict.empty() ? "FAILED" : verdict);
    if (log.empty()) continue;
    constexpr size_t kColumns = 80;
    std::string rule(kColumns, '=');
    absl::FPrintF(stderr,
                  "INFO: From Testing %s:\n"
                  "==================== Test output for %s:\n%s\n%s\n",
                  label, label, log, rule);
  }
  std::string link = ScriptEnv("FAKE_INVOCATION");
  if (!link.empty()) {
    Say(absl::StrCat("INFO: Streaming build results to: ", link));
  }
}

// $FAKE_LINES: raw lines of the summary, for the times Bazel reports.
// $TREE_PASSED: `LABEL` for a test that ran and `LABEL,cached` for one that
// Bazel's cache served. $FAKE_PARTIAL: the text the run ends with, without a
// newline, as a Bazel killed mid-line does.
void FakeBazel::PrintPassed() const {
  SayVariable("FAKE_LINES");
  int ran = 0;
  int total = 0;
  for (const std::string &entry : SplitWords(ScriptEnv("TREE_PASSED"))) {
    std::pair<std::string, std::string> parts =
        absl::StrSplit(entry, absl::MaxSplits(',', 1));
    if (!Selected(parts.first)) continue;
    ++total;
    if (parts.second.empty()) ++ran;
    absl::FPrintF(stderr, "%-60s %sPASSED in 0.1s\n", parts.first,
                  parts.second.empty() ? "" : "(cached) ");
  }
  if (total > 0) {
    absl::FPrintF(stderr, "Executed %d out of %d tests: all pass.\n", ran,
                  total);
  }
  absl::FPrintF(stderr, "%s", ScriptEnv("FAKE_PARTIAL"));
}

// $TREE_STATUS, or $TREE_STATUS_REMOTE and $TREE_STATUS_LOCAL for the part a
// tag filter selects.
int FakeBazel::TestStatus() const {
  std::string filter = Option(kTagFilters);
  bool local = filter == kLocalFilter;
  // What the run of the tests that run here prints, as its own failure (a
  // fetch, a sandbox).
  if (local) SayVariable("FAKE_LOCAL_OUT");
  // A verdict for a target that this run does not hold is no failure of it.
  Words targets = Targets();
  absl::btree_map<std::string, std::string> verdicts =
      Table(ScriptEnv("FAKE_VERDICTS"));
  if (!verdicts.empty() &&
      absl::c_none_of(targets, [&](const std::string &target) {
        return verdicts.contains(target);
      })) {
    return 0;
  }
  std::string part;
  if (local) part = ScriptEnv("TREE_STATUS_LOCAL");
  if (filter == "-no-remote-exec") part = ScriptEnv("TREE_STATUS_REMOTE");
  return part.empty() ? Code("TREE_STATUS") : Number(part);
}

// The Bazel that builds the gate's tools. $FAKE_BUILD_HANG names the tool whose
// build hangs, and $FAKE_STRAY_BUILD, `TOOL=FILE`, a file that building the
// tool leaves in the checkout. `out` is the script's third line, `out =
// out/bin`; a commit that rigs it names no directory that the gate would take.
absl::StatusOr<int> FakeBazel::Builds(std::string_view out) {
  bool after_base = absl::StartsWith(args_.front(), "--output_base=");
  std::string_view command = args_.at(after_base ? 1 : 0);
  if (command != "run" && (command != "test" || Has("--nobuild"))) {
    return Tests();
  }
  RETURN_IF_ERROR(Log(".argv", absl::StrCat(absl::StrJoin(args_, " "), "\n")));
  if (command == "test") return BuildsTests();
  // `//tools/diff_coverage:check` is the tool `diff_coverage/check`.
  std::string label = absl::StrReplaceAll(args_.back(), {{":", "/"}});
  std::string name(absl::StripPrefix(label, "//tools/"));
  RETURN_IF_ERROR(HangIf(Names("FAKE_BUILD_HANG", name)));
  std::string tools = ScriptEnv("FAKE_TOOLS");
  RETURN_IF_ERROR(Append(
      absl::StrCat(tools, ".env"),
      absl::StrCat(name, Has("--config=remote") ? " remote\n" : " local\n")));
  RETURN_IF_ERROR(Append(absl::StrCat(tools, ".head"),
                         absl::StrCat(Git({"rev-parse", "HEAD"}), "\n")));
  std::string binary = absl::StrCat(
      absl::StrReplaceAll(
          out,
          {{"out = out", absl::StrCat(syscalls::getcwd().value(), "/out")}}),
      "/tools/", name);
  RETURN_IF_ERROR(ScriptWriteFile(
      binary, ScriptReadFile(absl::StrCat(tools, "/", name)).value()));
  RETURN_IF_ERROR(syscalls::chmod(binary, kProgramMode));
  RETURN_IF_ERROR(
      ScriptWriteFile(absl::StrCat(binary, ".runfiles/_main/made"), ""));
  std::pair<std::string, std::string> stray =
      absl::StrSplit(ScriptEnv("FAKE_STRAY_BUILD"), absl::MaxSplits('=', 1));
  if (stray.first == name) {
    RETURN_IF_ERROR(ScriptWriteFile(stray.second, "stray\n"));
  }
  RETURN_IF_ERROR(WriteScript(name, binary));
  return 0;
}

// Tests "run" with the tools that were built.
absl::StatusOr<int> FakeBazel::BuildsTests() {
  std::string tools = ScriptEnv("FAKE_TOOLS");
  RETURN_IF_ERROR(Append(absl::StrCat(tools, ".env"), "test\n"));
  RETURN_IF_ERROR(Append(absl::StrCat(tools, ".testhead"),
                         absl::StrCat(Git({"rev-parse", "HEAD"}), "\n")));
  int code = Code("FAKE_TEST_STATUS");
  if (code != 0) Say("//x:t   FAILED in 0.1s");
  return code;
}

// Writes the script of `run --script_path`, in the words of Bazel's, which the
// gate reads. It cannot be started, as Bazel's own cannot under a --run_under:
// its launcher is not there once the tool is copied, and the script's arguments
// are the launcher's shell's, not the tool's. With $FAKE_NO_LAUNCHER it can, as
// in CI. $FAKE_BAD_SCRIPT: the tool whose script has another shape.
// $FAKE_QUOTED_ENV: the tool whose target has a variable the shell must
// unquote.
absl::Status FakeBazel::WriteScript(std::string_view name,
                                    const std::string &binary) const {
  std::string script = Option("--script_path=");
  if (ScriptEnv("FAKE_BAD_SCRIPT") == name) {
    return ScriptWriteFile(script, "exit 0\n");
  }
  std::string launcher = ScriptEnv("FAKE_NO_LAUNCHER").empty()
                             ? "/stage/launcher"
                             : syscalls::readlink("/proc/self/exe").value();
  RETURN_IF_ERROR(ScriptWriteFile(
      script,
      absl::StrCat("#!", launcher, "\nlaunch ", binary, "\ncd ", binary,
                   ".runfiles/_main && \\\n  exec env \\\n    FAKE_TARGET_ENV=",
                   ScriptEnv("FAKE_QUOTED_ENV") == name ? "'a b'" : name,
                   " \\\n  ", binary, " \"$@\"\n")));
  return syscalls::chmod(script, kProgramMode);
}

}  // namespace
}  // namespace dcfs

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  // A run that cannot do its part ends the program with the error.
  return dcfs::FakeBazel(words[1], {words.begin() + 2, words.end()})
      .Run()
      .value();
}
