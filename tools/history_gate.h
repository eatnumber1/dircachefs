// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The history gate (docs/plan/notes/rule-mechanization/README.md, plan item
// 1): the protections of AGENTS.md that compare a change with main, which no
// hermetic Bazel test can see. tools/history_gate_main.cc is its command; the
// pure parts of it are here.
#ifndef DCFS_TOOLS_HISTORY_GATE_H_
#define DCFS_TOOLS_HISTORY_GATE_H_

#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The scratch directory of a gate is /tmp/history_gate_scratch.XXXXXX. The
// gate writes its pid and the start time of its process (field 22 of
// /proc/PID/stat, in clock ticks since boot) into kScratchOwnerFile in it, so
// that a later gate can tell a directory of a gate that is gone (killed, and so
// never cleaned up) from that of one that runs: the pid alone is reused.
inline constexpr std::string_view kScratchPrefix = "history_gate_scratch.";
inline constexpr std::string_view kScratchOwnerFile = "gate.pid";

struct ScratchOwner {
  pid_t pid = 0;
  std::string started;
  bool operator==(const ScratchOwner &) const = default;
};

// The text of kScratchOwnerFile: `PID STARTED` and a newline.
std::string FormatScratchOwner(pid_t pid, std::string_view started);

// The owner a file of that text names, nothing for any other text.
std::optional<ScratchOwner> ParseScratchOwner(std::string_view text);

// The start time (field 22) in the text of a /proc/PID/stat; nothing if it has
// no such field. The command name, field 2, is in parentheses and may hold
// spaces and parentheses itself, so the fields are counted after the last `)`.
std::optional<std::string> StartTimeOfStat(std::string_view stat_text);

// The text a gate of `pid` writes into kScratchOwnerFile, given the text of its
// /proc/PID/stat: "" if that has no start time, which names no owner.
std::string ScratchOwnerText(pid_t pid, std::string_view stat_text);

// Whether `found` (an lstat, so a symlink is none) is a directory of `user`:
// the only kind of scratch directory a gate removes.
bool IsOwnDirectory(const struct stat &found, uid_t user);

// Whether a scratch directory, `found` by an lstat, is one a stopped gate of
// `user` left: its own directory, whose owner file (`owner_text`, asked only
// then) names a process that is gone (`stat_text`, the text of its
// /proc/PID/stat, is not found), or one whose start time is not the owner's:
// its pid was reused. A file that says nothing usable names no stopped gate;
// any other failure to look is the answer.
absl::StatusOr<bool> ScratchIsStale(
    const absl::StatusOr<struct stat> &found, uid_t user,
    absl::FunctionRef<absl::StatusOr<std::string>()> owner_text,
    absl::FunctionRef<absl::StatusOr<std::string>(pid_t)> stat_text);

// Whether the gate measures the coverage of a change to `path` itself: a C++
// source or header, or a C guest helper, under tools/ (the check reads no
// other kind), not under tools/agents/ (it has its own records) nor
// tools/kernel_bugs/ (hand-run reproducers, in no coverage object); and a C++
// source or header under bench/ (F4042).
bool IsDiffCoverageFile(std::string_view path);

// Whether `path` is of dcfs/, whose changed lines diff coverage judges in two
// rounds (RoundsOf).
bool IsProductFile(std::string_view path);

// Of `judged`, the files of dcfs/ that a finding of `verdict`, the output of
// //tools/diff_coverage:check, names: `FILE:LINE: WHAT` or `FILE: WHAT`. All
// of them if none does: a verdict this cannot read narrows nothing.
std::vector<std::string> OpenProductFiles(
    std::string_view verdict, const std::vector<std::string> &judged);

// The tests that depend on files of dcfs/, in the order diff coverage measures
// them: dcfs's own, and the others (nearly every guest test runs the daemon),
// which run only if the first leave a changed line uncovered. What the first
// cover, all of them together do, so a pass of the first is a pass.
struct CoverageRounds {
  std::vector<std::string> own;
  std::vector<std::string> others;
};
CoverageRounds RoundsOf(const std::vector<std::string> &tests);

// The measured seconds of the guests, from the text of
// test/qemu/guest_limits.bzl: a row is `"//label": (CLASS, RUNS, MEDIAN, MAX,
// DATE, BUILD),` and the median is what a run costs. A label with no row is
// not in the map.
absl::btree_map<std::string, double> MeasuredSeconds(
    std::string_view guest_limits);

// What the order of the batches of the second round rests on (CoverageBatches).
struct BatchOrder {
  // The tests whose own sources the range changes or adds.
  std::vector<std::string> range_own;
  // MeasuredSeconds.
  absl::btree_map<std::string, double> seconds;
};

// `tests` in batches, the first of `first_size` and each next twice as large
// (the last may be shorter), in one order
// that depends on nothing but the inputs, so every run chooses the same: the
// range's own tests first, then the rest, each group by measured seconds,
// quick first, the slowest last. A test with no row in guest_limits.bzl is
// unmeasured (the class eternal) and comes after the measured ones of its
// group; ties go by label. The order decides cost and never the verdict:
// whatever is refused has seen every test.
std::vector<std::vector<std::string>> CoverageBatches(
    const std::vector<std::string> &tests, const BatchOrder &order,
    size_t first_size);

// Whether a changed file may bring tests of its own to the first round
// (Gate::SelectProductTests): a source of a test, a .cc, .c or .sh file, and
// not a file of dcfs/ (every guest depends on those) nor of tools/ (judged by
// its own tests). A header, a BUILD file, a .bzl file or a data file such as
// test_needs.txt is read by hundreds of guests, which the first round would
// bring in a bound's worth, or none.
bool BringsOwnTests(std::string_view path);

// Of `tests`, the tests that depend on `file`, those that can cover it. For a
// file of bench/: the tests outside //test/qemu (host tests) and the guest
// tests named bench_*, since dcfs_bench is carried in the initramfs of every
// guest test (which makes 760 of them depend on it) and the others run its
// helper subcommands at most, which host tests and bench.sh cover: a line of a
// helper refused for want of a test needs a host test. Any other file keeps
// them all.
std::vector<std::string> TestsThatCover(std::string_view file,
                                        const std::vector<std::string> &tests);

// The first `limit` errors of a failed Bazel run in `output`, each an `ERROR:`
// line without its prefix, then the line that follows it (the cause is often
// there; a Starlark stack, `Traceback` and its indented frames, is passed
// over to the message after it), as one string; Bazel's own `Build did NOT
// complete` and `Couldn't start the build` lines are no error of the build and
// are left out.
std::vector<std::string> FirstErrors(std::string_view output, size_t limit);

// The Bazel label of the source file `path` of the package `package`, a
// directory that holds it (`tools/a` and `tools/a/b/c.cc` is
// `//tools/a:b/c.cc`; the root package is "").
std::string SourceLabel(std::string_view package, std::string_view path);

// The repository rules of MODULE.bazel that fetch the model checker's jar and
// its community modules, by their `name`. A change to either call, on any line
// of it, is a change to the checker (the formal stage).
inline constexpr std::array<std::string_view, 2> kCheckerPins = {
    "tla2tools", "tla_community_modules"};

// The files that Bazel's `output` says a rule names and the tree does not have
// (`missing input file '//p:f'`), each once, in the
// order of their first line.
std::vector<std::string> MissingInputs(std::string_view output);

// The top-level calls of `text`, a MODULE.bazel, that name one of `names` as
// their `name = "..."` (either quote, any spacing), each as its lines without
// comments and blank lines. A call runs from a line outside any parentheses
// to the line that closes them (strings and comments do not count), whatever
// its lines start with. A change to a call is a change to its text, whichever
// line of it changed.
std::vector<std::string> NamedCalls(std::string_view text,
                                    const std::vector<std::string_view> &names);

// The options of the coverage build in `text`, a .bazelrc, in order: the lines
// of the command `coverage`, and those of any command for a configuration that
// these name by `--config=`, at any depth. A line's words are joined by one
// space, a line that a backslash continues is one line, and comments are none.
// An option of every build is not among them, nor is one of `coverage:NAME`
// for a NAME that they do not name.
std::vector<std::string> CoverageOptions(std::string_view text);

// The test roots of `text`, the contents of tools/test_roots.bzl, as Bazel
// targets (`//PACKAGE:every_test`): the strings of TEST_ROOT_PACKAGES.
std::vector<std::string> ReadRoots(std::string_view text);

// The Bazel summary line of the tests a run executed (`Executed 11 out of
// 1453 tests: ...`) in `output`: {run, total}; nothing if it has none.
struct GateCounts {
  int run = 0;
  int total = 0;
};
std::optional<GateCounts> ExecutedCounts(std::string_view output);

// What Bazel did in `output` when it restarted the run by itself, as it does
// when the remote cache has lost an input (`ERROR: ...: Lost inputs no longer
// available remotely: ...`; Bazel's --experimental_remote_cache_eviction_
// retries): the tests each attempt ran, in order (one `Executed N out of M
// tests` line each), the total of the last attempt, and how many errors said
// an input was lost. Nothing run: `run` is empty.
struct TestAttempts {
  std::vector<int> run;
  int total = 0;
  int lost_inputs = 0;
};
TestAttempts AttemptsOf(std::string_view output);

// The targets of `output` that Bazel reports FAILED or TIMEOUT in its summary
// (`//x:y FAILED in 1.2s`).
std::vector<std::string> FailedTargets(std::string_view output);

// The targets of `output` that Bazel reports PASSED in its summary, run or
// served from its cache (`//x:y (cached) PASSED in 1.2s`).
std::vector<std::string> PassedTargets(std::string_view output);

// What a failed `bazel build --keep_going` of the whole tree says failed: for
// each of its `ERROR:` lines (Bazel's `Build did NOT complete` one aside), the
// target the line names (`(from cc_library rule target //x:y)`), else the line
// up to its `: (Exit N)`; each once, in order. Empty if the output has none.
std::vector<std::string> FailedBuilds(std::string_view output);

// Why a Bazel run that ended with exit 34 failed, from the error blocks of
// its `output` (an `ERROR:` line and the lines after it that no other
// Bazel line starts): the remote service refusing the credential
// (UNAUTHENTICATED); a lost execution-update stream, whose action may have
// finished and been cached; any other Remote Execution Failure or exit-34
// action error. Each kind names its
// count and up to three target labels; only labels and counts are returned,
// never text of the output (headers, keys). Empty if the output has none.
std::string RemoteFailureKinds(std::string_view output);

// The BuildBuddy link of the last `INFO: Streaming build results to: URL`
// line of `output`; empty if it has none.
std::string InvocationLink(std::string_view output);

// The last 20 lines of the log of `target` (the last attempt) in `output`,
// between a `Test output for` line and a rule of = signs, as the lines the
// gate shows; empty if there is none.
std::vector<std::string> LogTail(std::string_view target,
                                 std::string_view output);

// The failing verdict lines (tools/verdict_lines.h) of the log of `target` in
// `output`, as LogTail finds it: each once, without colour, in order, the
// first 30 and then `... and N more`. Empty if the log has none, so a log
// whose failure is not a verdict line shows only its tail.
std::vector<std::string> FailingVerdicts(std::string_view target,
                                         std::string_view output);

// Whether a line of Bazel's output is one a reader needs to find a refusal.
bool IsShownLine(std::string_view line);

// A test that ran for over 300 s in `outputs` (a cached result is not
// reported), as `LABEL SECONDS`, slowest first.
std::vector<std::string> SlowTests(const std::vector<std::string> &outputs);

// The tests Bazel lists in the build event file of `bazel test --nobuild
// --build_event_json_file=FILE` (one JSON object per line): each target with
// a `targetConfigured` event that has a `testSize`, except those whose
// `targetCompleted` event is `aborted` with the reason SKIPPED, which is how
// Bazel leaves out a target incompatible with the platform. An error when a
// line is not JSON, the file has no `buildFinished` event (it was cut short),
// or no test is configured at all. Tests that are all skipped are an empty set.
absl::StatusOr<absl::btree_set<std::string>> TestsInEvents(
    std::string_view events);

// The tests `bazel test` would run, from the events of its `--nobuild`
// listing: TestsInEvents less those the filters leave out, which the events do
// not tell. The filters are read from the canonical command line (rc files
// expanded) and applied as Bazel 9.2.0 does (TestSizeFilterConverter;
// TargetUtils.tagFilter over TestTargetUtils.sortTagsBySense). An error as
// TestsInEvents has them, and for no canonical command line, a size filter
// that leaves no size, a lang or timeout filter, or a tag filter naming a
// size, timeout, flaky or local value (Bazel counts those among the tags; the
// events do not list them).
absl::StatusOr<absl::btree_set<std::string>> TestsRunInEvents(
    std::string_view events);

// The tests of `base` that `tip` lacks, in order.
std::vector<std::string> LostTests(const absl::btree_set<std::string> &base,
                                   const absl::btree_set<std::string> &tip);

// One `Weakens:` entry of a commit of the range: the whole of what the author
// wrote after `Weakens:` (weakens_lines.h), and the commit's own date, in the
// author's zone (`git log --format=%as`), as YYYY-MM-DD.
struct WeakensEntry {
  std::string text;
  std::string date;
};

// What a waiver is judged against: TIP's run set, and whether a path exists at
// BASE and at TIP.
struct WaiverFacts {
  absl::btree_set<std::string> tip_run;
  absl::AnyInvocable<bool(std::string_view) const> exists_at_base;
  absl::AnyInvocable<bool(std::string_view) const> exists_at_tip;
  // The files the target `label` names as its own at BASE (its srcs, its guest
  // script, its data: the source files one step from it in the graph), as
  // paths. An error when they cannot be read.
  absl::AnyInvocable<absl::StatusOr<std::vector<std::string>>(
      std::string_view label) const>
      own_sources;
};

// The shape of an entry that can waive tests: `LABEL[, LABEL...]: REASON`, the
// labels (`//pkg:name`) separated by commas or spaces and ended by the colon
// after the last, REASON the rest. Nothing for an entry without that shape.
struct ParsedWeakens {
  std::vector<std::string> labels;
  std::string reason;
};
std::optional<ParsedWeakens> ParseWeakensEntry(std::string_view text);

// Whether the entry `text` gives a label a reason of the three below but does
// not begin with it (`FILE //a:t: moved to //x:t`): it can waive no test,
// whatever the run set says.
bool MisplacedWaiver(std::string_view text);

// Why `reason` is none of the three that waive a test that stopped running, or
// empty when it is one and holds: `moved to //x:t[, WHY]` or `subsumed by`
// (//x:t is in TIP's run set); `subject deleted: PATH[, WHY]` (PATH exists at
// BASE, not at TIP, and is no test: no test file, none of the files `label`
// names as its own at BASE); `russ YYYY-MM-DD: "words"` (a real date not after
// `date`, the commit's, and words). What the gate cannot know is
// Integration's.
std::string WaiverProblem(std::string_view reason, std::string_view label,
                          std::string_view date, const WaiverFacts &facts);

// An entry that is written as a waiver and can waive no test, by its words
// alone.
struct UnusableWaiver {
  size_t entry = 0;  // its index
  std::string problem;
};

// The entries whose reason is one of the three of WaiverProblem but breaks its
// form, or gives a test file as the subject: no list of tests is needed to say
// so. Judged only where the words are surely a waiver's (`moved to` a label,
// `russ` and a year), since prose of a living test may begin alike; and not
// where another entry of a sound form names every one of its labels.
// JudgeLostTest judges all of them again, with the run set.
std::vector<UnusableWaiver> UnusableWaivers(
    const std::vector<WeakensEntry> &entries);

// What the entries say of `label`, a test that BASE ran and TIP does not.
struct WaiverJudgement {
  // The index of the first entry that names `label` and gives a reason that
  // holds.
  std::optional<size_t> waived_by;
  // When none does: why each entry that names it does not waive it, one per
  // string, so a refusal can say. Empty when no entry names it.
  std::vector<std::string> problems;
};
WaiverJudgement JudgeLostTest(std::string_view label,
                              const std::vector<WeakensEntry> &entries,
                              const WaiverFacts &facts);

// The words of a refusal that say how to waive a test, the grammar exactly.
std::string WaiverGrammar();

// The refusal for the tests no entry waives: `FormatLostTests`, a `why:`
// paragraph with `problems` when there are any, and the way out with the
// grammar.
std::string FormatWaiverRefusal(const std::vector<std::string> &unwaived,
                                const std::vector<std::string> &problems);

// `N tests the gate runs at BASE no longer run at TIP:` and each label on a
// line of its own, all of them: a deleted package names every test.
std::string FormatLostTests(const std::vector<std::string> &lost);

// What the script of `bazel run --script_path` gives env(1) before the
// program: each `-u NAME` as two words and each `NAME=VALUE`, among them the
// target's own `env`. With Bazel 9.2.0 the script has `exec env \` and then
// one of them to a line. nullopt when it has no such line, or a value that the
// shell would read otherwise than as it stands.
std::optional<std::vector<std::string>> ScriptEnvironment(
    std::string_view script);

// The output base a workspace link of Bazel (bazel-out) points into: what
// precedes the last `/execroot/` in its target. nullopt for a target without
// it.
std::optional<std::string> OutputBaseOfLink(std::string_view target);

// The arguments of `busctl` that ask the user's systemd for a transient scope
// `name` holding `pids`, with the CPU weight `cpu_weight`, in the slice
// `slice` (empty: the manager's app.slice)
// (org.freedesktop.systemd1.Manager.StartTransientUnit). The call is bounded
// by busctl's own timeout; its result never decides a verdict.
std::vector<std::string> TransientScopeArguments(std::string_view name,
                                                 std::span<const pid_t> pids,
                                                 int cpu_weight,
                                                 std::string_view slice);

// The list of the tests a passed gate kept for the commit it judged (TIP), so
// that the next gate, whose BASE that commit is, does not analyse the tree
// again: the roots and the tests of that listing, under the lines of the key
// they depend on (the commit, the listing's arguments and filters, and the
// sources of the gate that made it).
struct KeptList {
  std::vector<std::string> roots;
  absl::btree_set<std::string> tests;
};

// How many kept lists stay in a repository.
inline constexpr size_t kKeptLists = 50;

// The text of a kept list: a version line, the key, the roots, the tests and a
// last line `end`, each part under a count line.
std::string FormatKeptList(const std::vector<std::string> &key,
                           const std::vector<std::string> &roots,
                           const absl::btree_set<std::string> &tests);

// A kept list's key and list, if `text` is a whole list (every count met, the
// `end` line last, nothing after it, at least one test), whatever its key.
struct ParsedKept {
  std::vector<std::string> key;
  KeptList list;
};
std::optional<ParsedKept> ParseKeptListAnyKey(std::string_view text);

// The list `text` holds, only if it is whole (every count met, the `end` line
// last, nothing after it, at least one test) and its key is `key`, line for
// line; otherwise nothing, and the caller lists as it always did.
std::optional<KeptList> ParseKeptList(std::string_view text,
                                      const std::vector<std::string> &key);

// The names of `lists` (name, modification time in seconds) to delete so that
// `keep` stay: the newest, by time and then by name.
std::vector<std::string> ListsToPrune(
    std::vector<std::pair<std::string, int64_t>> lists, size_t keep);

// The kernel variants of guest tests (the gate's group 3, history_gate_main.cc
// "kernel variants"): which of them a range's changed test files bring along.

// How many variants one changed file may bring along: a file that more
// variants depend on runs none of them and is left to the night run (measured
// over 2,163 commits: with this limit a commit that changes a test source runs
// a median of 4 variants, 0.9 guest minutes).
inline constexpr size_t kVariantLimit = 40;

// The tags of the variants as an attr() pattern (test/qemu/kernel_variants.bzl,
// KERNEL_TAGS), and the tool that every archive of guest scripts runs.
inline constexpr std::string_view kVariantTags = "dcfs-kernel-(6-12|7-3)";
// The tag of a variant whose base test is manual (NIGHT_TAG there).
inline constexpr std::string_view kNightOnlyTag = "dcfs-night-only";
inline constexpr std::string_view kArchiveTool =
    "//test/qemu:make_scripts_archive";

// Whether `path`, a file a range changed, is a test source or data a variant
// can depend on: under test/ or a testonly/, and not a BUILD file, a .bzl or
// a .md.
bool IsVariantSource(std::string_view path);

// What `bazel query --output=graph --nograph:factored` prints: each label with
// the labels it depends on (a line `"A" -> "B"` is an edge A to B).
using DependencyGraph =
    absl::btree_map<std::string, absl::btree_set<std::string>>;
DependencyGraph ParseDependencyGraph(std::string_view text);

// For each of `files` (labels), those of `targets` that depend on it, through
// any chain of edges of `graph` but this: an archive of guest scripts (a rule
// with an edge to kArchiveTool) takes every script of test/qemu/guest as an
// input, so its edges to .sh files say nothing of which test needs which
// script; a shell test has an edge of its own to its script. Recognised by its
// tool, not by its name; if that stops matching, a script falls under
// kVariantLimit and is printed.
absl::btree_map<std::string, absl::btree_set<std::string>> TargetsReaching(
    const DependencyGraph &graph, const absl::btree_set<std::string> &files,
    const absl::btree_set<std::string> &targets);

// The variants to run, and the files that bring too many: each with how many.
struct VariantChoice {
  absl::btree_set<std::string> run;
  absl::btree_map<std::string, size_t> over;
};

// Of `reach` (TargetsReaching's answer), the variants of each file with at most
// `limit` of them; a file with more is in `over`, and none of its variants
// runs for it (another file's may).
VariantChoice ChooseVariants(
    const absl::btree_map<std::string, absl::btree_set<std::string>> &reach,
    const absl::btree_set<std::string> &variants, size_t limit);

// Of the files of `reach` (TargetsReaching's answer), the scripts (.sh) that an
// archive of guest scripts takes as an input and that no variant of `variants`
// reaches: no test names them itself, so they are scripts that other scripts
// source, whose variants are left to the night run.
std::vector<std::string> SourcedScripts(
    const DependencyGraph &graph,
    const absl::btree_map<std::string, absl::btree_set<std::string>> &reach,
    const absl::btree_set<std::string> &variants);

// The variants that are no node of `graph`: a graph that lacks them is
// incomplete, and a file that no variant depends on cannot be told from one it
// depends on through them.
std::vector<std::string> MissingNodes(
    const DependencyGraph &graph, const absl::btree_set<std::string> &variants);

// A row of test/qemu/kernel_not_on.txt: the test that has no variant on a
// kernel (`LABEL | KERNEL`). Comments and blank lines are not rows.
struct NotOnRow {
  std::string label;
  std::string kernel;
  bool operator==(const NotOnRow &) const = default;
};
std::vector<NotOnRow> ParseNotOn(std::string_view text);

// Each row whose test depends on a file of `reach` that is not in `over`, with
// that file: a test that would run on a kernel it has no variant on.
std::vector<std::pair<NotOnRow, std::string>> NotOnHits(
    const std::vector<NotOnRow> &rows,
    const absl::btree_map<std::string, absl::btree_set<std::string>> &reach,
    const absl::btree_map<std::string, size_t> &over);

}  // namespace dcfs

#endif  // DCFS_TOOLS_HISTORY_GATE_H_
