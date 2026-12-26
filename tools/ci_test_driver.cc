// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_test_driver.h"

#include <linux/limits.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "tools/analyzer_dependents.h"
#include "tools/ci_test_weights.h"

namespace dcfs {

CiHost::~CiHost() = default;
namespace {

// The exit status of a shell that could not run a command (bash(1), "Exit
// Status": 127 when a command is not found).
constexpr int kCommandNotRun = 127;

// A line of the driver's log that the job logs read as evidence keeps the
// name of the script this replaced.
constexpr std::string_view kLogPrefix = "test.sh: ";

// The Bazel client: every one goes through the gate, which is always on.
constexpr std::string_view kGate[] = {"python3", "-I",
                                      "tools/agents/bazel_gate.py", "bazel"};

// In 28 CI runs these sanitizer runs never caught a bug and cost about 150
// busy minutes per run: the weekly workflow runs them (--weekly).
constexpr std::string_view kSanitizerWeeklyTests[] = {
    "//test/qemu:idle_long_test_uml",
    "//test/qemu:bench_full_test",
    "//test/qemu:pjdfstest_chown_test_ext4_uml",
    "//test/qemu:pjdfstest_chown_test_xfs_uml",
    "//test/qemu:pjdfstest_chown_test_btrfs_uml",
    "//test/qemu:pjdfstest_rename_test_ext4",
    "//test/qemu:pjdfstest_rename_test_xfs",
    "//test/qemu:pjdfstest_rename_test_btrfs",
    "//test/qemu:pjdfstest_rename2_test_ext4",
    "//test/qemu:pjdfstest_rename2_test_xfs",
    "//test/qemu:pjdfstest_rename2_test_btrfs",
    "//test/qemu:pjdfstest_rest_test_ext4",
    "//test/qemu:pjdfstest_rest2_test_ext4",
    "//test/qemu:pjdfstest_rest_test_xfs",
    "//test/qemu:pjdfstest_rest2_test_xfs",
    "//test/qemu:pjdfstest_rest_test_btrfs",
    "//test/qemu:pjdfstest_rest2_test_btrfs",
};

// Without KVM the QEMU pjdfstest shards run on ext4 only: under TCG it takes
// about 3500 s per file system (Phase 5.1), so all three would not fit a job.
// The chown shards run on UML and are not listed; nor are the suites
// pjdfstest_test_<fstype>, whose negative pattern would drop them with it.
constexpr std::string_view kWithoutKvmExcluded[] = {
    "//test/qemu:pjdfstest_rename_test_xfs",
    "//test/qemu:pjdfstest_rename_test_btrfs",
    "//test/qemu:pjdfstest_rename2_test_xfs",
    "//test/qemu:pjdfstest_rename2_test_btrfs",
    "//test/qemu:pjdfstest_rest_test_xfs",
    "//test/qemu:pjdfstest_rest2_test_xfs",
    "//test/qemu:pjdfstest_rest_test_btrfs",
    "//test/qemu:pjdfstest_rest2_test_btrfs",
};

// The rank of each size in a shard's order, `bazel`'s `size` attribute.
constexpr std::string_view kSizeRanks[] = {"small", "medium", "large",
                                           "enormous"};

// The tag of the targets of Clang's Static Analyzer library
// (tools/analyzer_dependents.h): only the `static-analyzer` job asks for it.
constexpr std::string_view kStaticAnalyzerTag = kAnalyzerTag;

// The tag of the test that runs clang-tidy over every file of ours. A changed
// header lints hundreds of files anew, up to five hours of processor time, so
// only the `clang-tidy` job asks for it.
constexpr std::string_view kClangTidyTag = "clang_tidy";

struct Options {
  std::string shard;
  std::string tag;
  std::string sizes = "small,medium,large,enormous";
  bool print_queries = false;
  bool list = false;
  bool weekly = false;
  bool include_manual = false;
  bool accelerator = false;
  std::string keep_logs;
  std::vector<std::string> targets;
  std::vector<std::string> bazel_args;
  std::vector<std::string> config_args;  // the build options among them
};

// Whether `arg` is one of the driver's switches, which then is on.
bool TakeSwitch(std::string_view arg, Options &options) {
  bool *option = nullptr;
  if (arg == "--accelerator") option = &options.accelerator;
  if (arg == "--list") option = &options.list;
  if (arg == "--print-queries") option = &options.print_queries;
  if (arg == "--weekly") option = &options.weekly;
  if (arg == "--include-manual") option = &options.include_manual;
  if (option == nullptr) return false;
  *option = true;
  return true;
}

// Whether `arg` is one of the driver's options with a value, which then has
// it.
bool TakeValue(std::string_view arg, Options &options) {
  if (absl::ConsumePrefix(&arg, "--shard=")) {
    options.shard = arg;
  } else if (absl::ConsumePrefix(&arg, "--sizes=")) {
    options.sizes = arg;
  } else if (absl::ConsumePrefix(&arg, "--tag=")) {
    options.tag = arg;
  } else if (absl::ConsumePrefix(&arg, "--targets=")) {
    options.targets = absl::StrSplit(arg, ',', absl::SkipEmpty());
  } else if (absl::ConsumePrefix(&arg, "--keep-logs=")) {
    options.keep_logs = arg;
  } else {
    return false;
  }
  return true;
}

// The driver's own arguments are consumed; every other one goes to Bazel, and
// the build options among those (--config=, --define=) go to cquery too: it
// takes the build options but not the test options (--test_timeout, ...).
Options ParseOptions(std::span<const std::string> args) {
  Options options;
  for (const std::string &arg : args) {
    if (TakeSwitch(arg, options) || TakeValue(arg, options)) continue;
    options.bazel_args.push_back(arg);
    if (absl::StartsWith(arg, "--config=") ||
        absl::StartsWith(arg, "--define=")) {
      options.config_args.push_back(arg);
    }
  }
  return options;
}

std::vector<std::string> SizeList(const Options &options) {
  return absl::StrSplit(options.sizes, absl::ByAnyChar(", \t\n"),
                        absl::SkipEmpty());
}

// The cquery expression of the tests of `size` this invocation may run. Tests
// tagged `manual` run only when asked for by name (the
// stress_random_test_*): `bazel test //...` skips them, and so must this. With
// --tag only the tests with that tag; without, none tagged `xfstests` (they
// are the `xfstests` job's) or `clang_tidy` (likewise). Never one tagged
// `llvm_static_analyzer` unless that is the tag asked for. --include-manual
// with --tag keeps the tagged tests that are `manual`, for a job whose tagged
// tests are manual by design (the weekly sibylfs_full shards, which no `//...`
// may run).
std::string Query(const Options &options, std::string_view size) {
  if (options.tag == kStaticAnalyzerTag) {
    return absl::StrCat("attr(size, '^", size, "$', attr(tags, '", options.tag,
                        "', tests(//...))) except attr(tags, 'manual', "
                        "tests(//...))");
  }
  if (!options.tag.empty()) {
    return absl::StrCat("attr(size, '^", size, "$', attr(tags, '", options.tag,
                        "', tests(//...))) except attr(tags, '",
                        options.include_manual ? "" : "manual|",
                        kStaticAnalyzerTag, "', tests(//...))");
  }
  return absl::StrCat("attr(size, '^", size,
                      "$', tests(//...)) except attr(tags, 'manual|xfstests|",
                      kClangTidyTag, "|", kStaticAnalyzerTag,
                      "', tests(//...))");
}

struct SuiteTest {
  std::string size;
  std::string label;
};

bool IsSanitizer(const Options &options) {
  return std::ranges::any_of(options.config_args, [](const std::string &arg) {
    return arg == "--config=asan" || arg == "--config=ubsan" ||
           arg == "--config=msan";
  });
}

// In the order the lists give them, a label in both twice: it is the order of
// the `-LABEL` arguments of `bazel test`.
std::vector<std::string> ExcludedLabels(const Options &options,
                                        const CiEnvironment &environment) {
  std::vector<std::string> excluded;
  if (!environment.kvm) {
    excluded.insert(excluded.end(), std::begin(kWithoutKvmExcluded),
                    std::end(kWithoutKvmExcluded));
  }
  if (IsSanitizer(options) && !options.weekly) {
    excluded.insert(excluded.end(), std::begin(kSanitizerWeeklyTests),
                    std::end(kSanitizerWeeklyTests));
  }
  return excluded;
}

std::vector<std::string> Argv(std::span<const std::string_view> prefix,
                              std::vector<std::string> rest) {
  std::vector<std::string> argv(prefix.begin(), prefix.end());
  argv.insert(argv.end(), std::make_move_iterator(rest.begin()),
              std::make_move_iterator(rest.end()));
  return argv;
}

// The output of a Bazel command of the listing, or why it failed. A command
// that ran and failed is Aborted: Bazel said why on standard error.
absl::StatusOr<std::string> Capture(CiHost &host,
                                    std::vector<std::string> command) {
  ASSIGN_OR_RETURN(CiProcessResult result,
                   host.Run(Argv(kGate, std::move(command)), true));
  if (result.exit_code != 0) {
    return AbortedErrorBuilder() << "exit " << result.exit_code;
  }
  return std::move(result.output);
}

// The tests a run may choose from.
struct Listing {
  std::vector<SuiteTest> tests;
  // The labels listed that the configuration cannot build, which Bazel would
  // skip.
  std::vector<std::string> incompatible;
};

// Adds the tests of one size: the labels `bazel query` lists, each in `tests`
// or, when `bazel cquery` of exactly those labels finds it incompatible, in
// `incompatible`.
absl::Status ListSize(const Options &options, std::string_view size,
                      CiHost &host, Listing &listing) {
  ASSIGN_OR_RETURN(
      std::string output,
      Capture(host, {"query", Query(options, size), "--output=label"}));
  std::string_view names = output;
  while (absl::ConsumeSuffix(&names, "\n")) {
  }
  if (names.empty()) return absl::OkStatus();
  // One label per line: query takes any white space between them.
  // --query_file: `bazel help cquery --long` says "query will read the
  // query from the file named here"; a command line holds fewer labels.
  ASSIGN_OR_RETURN(std::string path,
                   host.WriteTemporaryFile(absl::StrCat("set(", names, ")\n")));
  std::vector<std::string> cquery = {"cquery"};
  cquery.insert(cquery.end(), options.config_args.begin(),
                options.config_args.end());
  cquery.emplace_back(absl::StrCat("--query_file=", path));
  cquery.emplace_back("--output=starlark");
  cquery.emplace_back(
      "--starlark:expr='' if 'IncompatiblePlatformProvider' in "
      "str(providers(target)) else str(target.label)");
  absl::StatusOr<std::string> compatible = Capture(host, std::move(cquery));
  host.RemoveFile(path);
  if (!compatible.ok()) return compatible.status();
  absl::btree_set<std::string_view> kept;
  for (std::string_view line : absl::StrSplit(*compatible, '\n')) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::ByAnyChar(" \t\r\f\v"), absl::SkipEmpty());
    if (fields.empty()) continue;
    std::string_view label = fields.front();
    absl::ConsumePrefix(&label, "@@");
    kept.insert(label);
    listing.tests.push_back(
        {.size = std::string(size), .label = std::string(label)});
  }
  for (std::string_view label : absl::StrSplit(names, '\n')) {
    if (!kept.contains(label)) listing.incompatible.emplace_back(label);
  }
  return absl::OkStatus();
}

// The `SIZE LABEL` pairs the tests this invocation may run, before sharding.
// `bazel query` lists the set without analysing it, so the `manual` fixture
// //third_party/tlaplus:tlc_classes_test_unknown_fixture, which fails analysis
// by design, is only named and dropped by `except`; cquery of the expression
// would analyse `tests(//...)` and fail. Either failing fails the listing (no
// --keep_going: a test whose analysis breaks must not drop out).
absl::StatusOr<Listing> ListSuite(const Options &options, CiHost &host) {
  Listing listing;
  for (const std::string &size : SizeList(options)) {
    RETURN_IF_ERROR(ListSize(options, size, host, listing));
  }
  return listing;
}

// Whether `text` is all decimal digits (and not empty).
bool IsNumber(std::string_view text) {
  return !text.empty() && std::ranges::all_of(text, absl::ascii_isdigit);
}

// The row of `label` in the table of long tests, or the table's end.
const std::pair<std::string_view, int> *FindSeconds(std::string_view label) {
  return std::ranges::find_if(kTestSeconds, [label](const auto &entry) {
    return entry.first == label;
  });
}

// FNV-1a (64 bits) of `label`: the same in every build and process, which
// absl::Hash is not.
uint64_t LabelHash(std::string_view label) {
  constexpr uint64_t kOffsetBasis = 0xcbf29ce484222325;
  constexpr uint64_t kPrime = 0x100000001b3;
  uint64_t hash = kOffsetBasis;
  for (char c : label) {
    hash ^= static_cast<unsigned char>(c);
    hash *= kPrime;
  }
  return hash;
}

// The shard, of those `seconds` counts, for a test of the default weight: the
// one its label's hash names, or the first after it that this test does not
// take over `limit` seconds, or, if there is none, the lightest.
size_t ShardOf(std::string_view label, const std::vector<int64_t> &seconds,
               int64_t limit) {
  size_t home = LabelHash(label) % seconds.size();
  for (size_t step = 0; step < seconds.size(); ++step) {
    size_t shard = (home + step) % seconds.size();
    if (seconds[shard] + kDefaultTestSeconds <= limit) return shard;
  }
  return static_cast<size_t>(std::ranges::min_element(seconds) -
                             seconds.begin());
}

// The tests of a deal, in the order of their size's rank, then label.
using SortedTests = absl::btree_set<std::pair<size_t, std::string>>;

// The labels of shard `index` of `count`, pointers into `sorted`. Every target
// is in exactly one shard. The tests of the table (tools/ci_test_weights.h) are
// dealt first, longest first, each to the shard with the least seconds so far,
// the lowest index on a tie: a few tests take most of the time. The others go
// where their label's hash says while that shard has less than its share of the
// seconds (ShardOf), so the shards stay equal and an added or deleted test
// moves few others: each CI shard has a disk cache of its own, which a test
// that moves does not find.
absl::btree_set<const std::string *> DealtTo(size_t index, size_t count,
                                             const SortedTests &sorted) {
  std::vector<std::pair<int, const std::string *>> timed;
  std::vector<const std::string *> untimed;
  int64_t total = 0;
  for (const auto &entry : sorted) {
    const std::string &label = entry.second;
    const auto *found = FindSeconds(label);
    if (found == std::end(kTestSeconds)) {
      untimed.push_back(&label);
      total += kDefaultTestSeconds;
    } else {
      timed.emplace_back(found->second, &label);
      total += found->second;
    }
  }
  std::ranges::stable_sort(
      timed, [](const auto &a, const auto &b) { return a.first > b.first; });
  std::vector<int64_t> seconds(count, 0);
  absl::btree_set<const std::string *> mine;
  for (const auto &[weight, label] : timed) {
    size_t lightest = static_cast<size_t>(std::ranges::min_element(seconds) -
                                          seconds.begin());
    seconds[lightest] += weight;
    if (lightest == index) mine.insert(label);
  }
  // Each shard's share, rounded up.
  int64_t limit = (total + std::ssize(seconds) - 1) / std::ssize(seconds);
  for (const std::string *label : untimed) {
    size_t shard = ShardOf(*label, seconds, limit);
    seconds[shard] += kDefaultTestSeconds;
    if (shard == index) mine.insert(label);
  }
  return mine;
}

// The labels of the shard `shard` (I/N) of `listing`, sorted (small, medium,
// large, enormous, then by label), into `targets` (DealtTo).
// The exit status of a command that cannot deal (2 for a `shard` that is no
// I/N, 1 for an unknown size), with the reason written, else 0.
int Deal(std::string_view shard, const std::vector<SuiteTest> &listing,
         CiHost &host, std::vector<std::string> &targets) {
  std::string_view index_text = shard.substr(0, shard.rfind('/'));
  std::string_view count_text = shard.substr(shard.find('/') + 1);
  uint64_t index = 0;
  uint64_t count = 0;
  if (!IsNumber(index_text) || !IsNumber(count_text) ||
      !absl::SimpleAtoi(index_text, &index) ||
      !absl::SimpleAtoi(count_text, &count) || count < 1 || index >= count) {
    host.Err("usage: --shard=I/N   (0 <= I < N, N >= 1)\n");
    return 2;
  }
  SortedTests sorted;
  bool unknown = false;
  for (const SuiteTest &test : listing) {
    const auto *rank = std::ranges::find(kSizeRanks, test.size);
    if (rank == std::end(kSizeRanks)) {
      host.Err(absl::StrCat("shard: unknown size \"", test.size, "\" for ",
                            test.label, "\n"));
      unknown = true;
    } else {
      sorted.emplace(static_cast<size_t>(rank - std::begin(kSizeRanks)),
                     test.label);
    }
  }
  if (unknown) return 1;
  absl::btree_set<const std::string *> mine = DealtTo(index, count, sorted);
  for (const auto &entry : sorted) {
    if (mine.contains(&entry.second)) targets.push_back(entry.second);
  }
  return 0;
}

// What the listing keeps: with --weekly only the weekly deferred tests, and
// never one of `excluded`.
void Filter(const Options &options, const std::vector<std::string> &excluded,
            std::vector<SuiteTest> &listing) {
  if (options.weekly) {
    std::erase_if(listing, [](const SuiteTest &test) {
      return std::ranges::find(kSanitizerWeeklyTests, test.label) ==
             std::end(kSanitizerWeeklyTests);
    });
  }
  absl::btree_set<std::string> dropped(excluded.begin(), excluded.end());
  std::erase_if(listing, [&dropped](const SuiteTest &test) {
    return dropped.contains(test.label);
  });
}

// The listing failed: say so, and why where Bazel did not.
int ListingFailed(const Options &options, const absl::Status &failed,
                  CiHost &host) {
  if (!absl::IsAborted(failed)) {
    host.Err(absl::StrCat(kLogPrefix, failed.ToString(), "\n"));
  }
  host.Err(absl::StrCat(
      kLogPrefix, "the listing of the tests failed (sizes ", options.sizes,
      "): a failed listing is no answer, not an empty one\n"));
  return 1;
}

// Chooses the targets of shard `shard` into `targets`. The exit status of a
// run that goes no further, or none to go on with `targets`.
std::optional<int> ChooseShard(const Options &options, std::string_view shard,
                               const std::vector<std::string> &excluded,
                               CiHost &host,
                               std::vector<std::string> &targets) {
  absl::StatusOr<Listing> listed = ListSuite(options, host);
  if (!listed.ok()) return ListingFailed(options, listed.status(), host);
  // Only the job that names the tag runs its manual tests: one it cannot
  // build is run by nothing, and the job would be green without it.
  if (!options.tag.empty() && options.include_manual &&
      !listed->incompatible.empty()) {
    host.Err(absl::StrCat(
        kLogPrefix, listed->incompatible.size(), " of the ",
        listed->incompatible.size() + listed->tests.size(), " tests of tag ",
        options.tag, " cannot run in this configuration (",
        absl::StrJoin(options.config_args, " "),
        "), and no other job runs them: ",
        absl::StrJoin(listed->incompatible, " "),
        "\nfix: make them compatible with it, or take the tag off them\n"));
    return 1;
  }
  std::vector<SuiteTest> *listing = &listed->tests;
  Filter(options, excluded, *listing);
  if (listing->empty()) {
    host.Err(absl::StrCat(
        kLogPrefix, "the listing is empty (sizes ", options.sizes,
        options.tag.empty() ? "" : absl::StrCat(", tag ", options.tag),
        "): a run that tests nothing is no answer\n"));
    return 1;
  }
  std::vector<std::string> dealt;
  if (int failed = Deal(shard, *listing, host, dealt); failed != 0) {
    return failed;
  }
  host.Err(absl::StrCat(kLogPrefix, "shard ", shard, " of sizes ",
                        options.sizes, ": ", dealt.size(), " test targets\n"));
  // The evidence of a large-tier pass is this log: Bazel's summary names
  // neither the tests the run was to test nor their sizes.
  absl::btree_set<std::string> kept(dealt.begin(), dealt.end());
  for (const SuiteTest &test : *listing) {
    if (kept.contains(test.label)) {
      host.Err(absl::StrCat(kLogPrefix, "listed ", test.size, " ", test.label,
                            "\n"));
    }
  }
  if (dealt.empty()) {
    // Only a shard of N dealt out of fewer than N targets: the listing is
    // not empty (above).
    host.Err(absl::StrCat(kLogPrefix, "nothing to test in this shard\n"));
    return 0;
  }
  targets = std::move(dealt);
  return std::nullopt;
}

// The options of `bazel test` that write the profile: where CI wants it.
// Fails when the directory of the profile cannot be made.
absl::StatusOr<std::vector<std::string>> ProfileArgs(std::string_view profile,
                                                     CiHost &host) {
  std::string directory = std::filesystem::path(profile).parent_path().string();
  RETURN_IF_ERROR(host.MakeDirectories(directory.empty() ? "." : directory));
  // The label and primary output let tools/ci_profile.cc tell a third-party
  // action from ours. The compact execution log (zstd; 0.9 MB for a fast-tier
  // run) shows what each spawn ran and whether it hit the cache.
  std::string_view base = profile;
  absl::ConsumeSuffix(&base, ".json.gz");
  return std::vector<std::string>{
      absl::StrCat("--profile=", profile), "--generate_json_trace_profile",
      "--experimental_profile_include_target_label",
      "--experimental_profile_include_primary_output",
      absl::StrCat("--execution_log_compact_file=", base, ".execlog.zst")};
}

// The name of the directory that keeps a failed run's logs: the arguments
// with every character but a letter, a digit or a newline an underscore (the
// shell's `tr -c 'A-Za-z0-9\n' _`), or "all" without arguments. Of a name
// longer than a file system takes, the end: the arguments of a workflow's step
// come after those its script adds to each.
std::string LogLabel(std::span<const std::string> args) {
  std::string joined = absl::StrJoin(args, " ");
  if (joined.empty()) joined = "all";
  for (char &c : joined) {
    if (!absl::ascii_isalnum(static_cast<unsigned char>(c)) && c != '\n') {
      c = '_';
    }
  }
  std::string_view label = joined;
  while (absl::ConsumeSuffix(&label, "\n")) {
  }
  if (label.size() > NAME_MAX) label.remove_prefix(label.size() - NAME_MAX);
  return std::string(label);
}

void KeepLogs(std::string_view label, CiHost &host) {
  if (absl::Status kept = host.KeepTestLogs(label); !kept.ok()) {
    host.Err(absl::StrCat(kLogPrefix, kept.ToString(), "\n"));
  }
}

// `bazel test` of `targets`, and when it fails the logs of the run kept.
int RunTest(std::span<const std::string> args, const Options &options,
            const CiEnvironment &environment,
            const std::vector<std::string> &targets, bool whole_suite,
            CiHost &host) {
  std::vector<std::string> test = {"test", "--keep_going"};
  if (!environment.profile.empty()) {
    absl::StatusOr<std::vector<std::string>> profile =
        ProfileArgs(environment.profile, host);
    if (!profile.ok()) {
      host.Err(absl::StrCat(kLogPrefix, profile.status().ToString(), "\n"));
      return 1;
    }
    test.insert(test.end(), profile->begin(), profile->end());
  }
  if (whole_suite) {
    // The whole suite is a pattern, which names the analyzer's library as
    // well as its test: the listings leave both out by query, this by tag.
    for (std::string_view flag :
         {"--build_tag_filters=-", "--test_tag_filters=-"}) {
      test.emplace_back(absl::StrCat(flag, kStaticAnalyzerTag));
    }
  }
  test.insert(test.end(), options.bazel_args.begin(), options.bazel_args.end());
  test.emplace_back("--");
  test.insert(test.end(), targets.begin(), targets.end());
  absl::StatusOr<CiProcessResult> ran = host.Run(Argv(kGate, test), false);
  int status = kCommandNotRun;
  if (ran.ok()) {
    status = ran->exit_code;
  } else {
    host.Err(absl::StrCat(kLogPrefix, ran.status().ToString(), "\n"));
  }
  if (status != 0) {
    // Keep the logs of this invocation (the next one may use another
    // configuration, and bazel-testlogs only follows the latest). A `bazel
    // test` that could not start counts: the logs of an earlier run of the
    // job are still there.
    KeepLogs(LogLabel(args), host);
  }
  host.Err(absl::StrCat(host.AcceleratorLine(), "\n"));
  return status;
}

// Whether the xfstests shards (--tag=xfstests...) test nothing here. They need
// KVM: under TCG one takes hours (the generic tests are file system work for
// the guest's own CPU) and a backing file system's six would not fit a job.
// Says so in the log.
bool SkipsXfstests(const Options &options, const CiEnvironment &environment,
                   CiHost &host) {
  if (!absl::StartsWith(options.tag, "xfstests") || options.list ||
      options.print_queries || environment.kvm) {
    return false;
  }
  host.Err(absl::StrCat(kLogPrefix,
                        "no KVM on this runner: the xfstests shards (--tag=",
                        options.tag, ") are not run\n"));
  return true;
}

// A query the host runs, for the search of tools/analyzer_dependents.h: a
// failure of the host to run it is its status, and one that ran and exited
// with a status is an error that keeps the exit status.
class HostQuery {
 public:
  explicit HostQuery(CiHost &host) : host_(host) {}

  absl::StatusOr<std::string> operator()(std::span<const std::string> args) {
    absl::StatusOr<CiProcessResult> queried = host_.Run(
        Argv(kGate, std::vector<std::string>(args.begin(), args.end())), true);
    if (!queried.ok()) return queried.status();
    if (queried->exit_code != 0) {
      exit_code_ = queried->exit_code;
      return absl::InternalError(absl::StrCat("exit ", exit_code_));
    }
    return std::move(queried->output);
  }

  // The exit status of the query that failed, or 0 if the host did not run it.
  int exit_code() const { return exit_code_; }

 private:
  CiHost &host_;
  int exit_code_ = 0;
};

// The exit status of a run that must not go on because an untagged target
// depends on the analyzer's library, or on a target that does (the search is
// tools/analyzer_dependents.h's, the history gate's too), or none to go on.
std::optional<int> RefuseUntaggedDependents(const Options &options,
                                            CiHost &host) {
  if (options.tag == kStaticAnalyzerTag) return std::nullopt;
  HostQuery query(host);
  absl::StatusOr<std::vector<std::string>> named =
      FindUntaggedDependents(query);
  if (!named.ok()) {
    // A query that ends with a status ends the run with it: it is the status
    // of a signal that stopped the gate, which the run passes on.
    if (query.exit_code() == 0) {
      host.Err(absl::StrCat(kLogPrefix, named.status().ToString(), "\n"));
    }
    host.Err(absl::StrCat(
        kLogPrefix,
        "the query for targets that depend on the static analyzer failed: "
        "a failed query is no answer, not an empty one\n"));
    return query.exit_code() != 0 ? query.exit_code() : 1;
  }
  if (named->empty()) return std::nullopt;
  host.Err(absl::StrCat(kLogPrefix, UntaggedDependentsProblem(*named),
                        "\nfix: ", UntaggedDependentsFix(), "\n"));
  return 1;
}

// Everything, less the tests `excluded`.
std::vector<std::string> WholeSuite(const std::vector<std::string> &excluded) {
  std::vector<std::string> targets = {"//..."};
  for (const std::string &label : excluded) {
    targets.emplace_back(absl::StrCat("-", label));
  }
  return targets;
}

// Whether this invocation is only about the last one's tests: it has then kept
// their logs or said their accelerator.
bool ReportsOnly(const Options &options, CiHost &host) {
  if (!options.keep_logs.empty()) KeepLogs(options.keep_logs, host);
  if (options.accelerator) {
    host.Out(absl::StrCat(host.AcceleratorLine(), "\n"));
  }
  return options.accelerator || !options.keep_logs.empty();
}

void PrintQueries(const Options &options, CiHost &host) {
  for (const std::string &size : SizeList(options)) {
    host.Out(absl::StrCat(Query(options, size), "\n"));
  }
}

}  // namespace

int DriveCiTest(std::span<const std::string> args,
                const CiEnvironment &environment, CiHost &host) {
  Options options = ParseOptions(args);
  if (ReportsOnly(options, host)) return 0;
  if (!options.targets.empty()) {
    return RunTest(args, options, environment, options.targets, false, host);
  }
  if (SkipsXfstests(options, environment, host)) return 0;
  if (options.print_queries) {
    PrintQueries(options, host);
    return 0;
  }
  if (std::optional<int> refused = RefuseUntaggedDependents(options, host)) {
    return *refused;
  }

  std::vector<std::string> excluded = ExcludedLabels(options, environment);
  std::vector<std::string> targets;
  // A tag or --weekly selects test targets, which only the shard path lists.
  std::string shard = options.shard;
  if (shard.empty() && (!options.tag.empty() || options.weekly)) {
    shard = "0/1";
  }
  if (shard.empty()) {
    targets = WholeSuite(excluded);
  } else if (std::optional<int> done =
                 ChooseShard(options, shard, excluded, host, targets)) {
    return *done;
  }
  if (options.list) {
    for (const std::string &target : targets) {
      host.Out(absl::StrCat(target, "\n"));
    }
    return 0;
  }
  return RunTest(args, options, environment, targets, shard.empty(), host);
}

}  // namespace dcfs
