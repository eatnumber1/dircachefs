// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_driver_cases.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

// The suite the stand-in's `bazel query` lists: two of the weekly deferred
// tests, two of the pjdfstests that need KVM, and a test that is incompatible
// with the configuration.
CiCanned Suite() {
  CiCanned canned;
  canned.labels_of_size = {
      {"small", {"//a:small_1", "//a:small_2"}},
      {"medium", {"//m:medium_1"}},
      {"large",
       {"//t:large_c", "//t:large_a", "//t:large_b",
        "//test/qemu:pjdfstest_rename_test_xfs",
        "//test/qemu:pjdfstest_test_ext4", "//test/qemu:idle_long_test_uml",
        "//test/qemu:pjdfstest_chown_test_ext4_uml"}},
      {"enormous",
       {"//e:enormous_a", "//test/qemu:pjdfstest_rest_test_btrfs",
        "//test/qemu:bench_full_test"}},
  };
  canned.incompatible = {"//t:large_c"};
  return canned;
}

CiCase Make(std::string name, std::vector<std::string> args, bool kvm = false,
            std::string profile = "") {
  return {.name = std::move(name),
          .args = std::move(args),
          .kvm = kvm,
          .profile = std::move(profile),
          .canned = Suite()};
}

std::string Bracketed(std::span<const std::string> args) {
  std::vector<std::string> quoted;
  for (const std::string &arg : args) {
    quoted.push_back(absl::StrCat("[", absl::CEscape(arg), "]"));
  }
  return absl::StrJoin(quoted, " ");
}

// Where the gate's command, and a query's expression, are in its argv:
// tools/bazel COMMAND EXPRESSION...
constexpr size_t kCommandIndex = 1;
constexpr size_t kQueryExpressionIndex = 2;

// The exit statuses the stand-in gives, which the goldens show.
constexpr int kQueryExit = 3;
constexpr int kCqueryExit = 1;
constexpr int kTestExit = 3;
constexpr int kOtherTestExit = 1;
constexpr int kShardTestExit = 4;

// The weekly sibylfs-weekly job's deal: its shards, and the shards of each
// kind of sibylfs_full test (//test/qemu).
constexpr int kSibylfsJobShards = 4;
constexpr int kSibylfsTestShards = 16;

}  // namespace

std::vector<CiCase> CiCases() {
  std::vector<CiCase> cases;
  cases.push_back(Make("print_queries_default_sizes", {"--print-queries"}));
  cases.push_back(Make("print_queries_three_sizes",
                       {"--print-queries", "--sizes=small,large,enormous"}));
  cases.push_back(
      Make("print_queries_tag",
           {"--print-queries", "--tag=xfstests-ext4", "--sizes=large"}));
  for (std::string_view fs : {"xfs", "btrfs"}) {
    cases.push_back(
        Make(absl::StrCat("print_queries_tag_", fs),
             {"--print-queries", absl::StrCat("--tag=xfstests-", fs),
              "--sizes=large"}));
  }
  cases.push_back(Make("print_queries_other_tag",
                       {"--print-queries", "--tag=nfs", "--sizes=large"}));
  cases.push_back(
      Make("print_queries_xfstests_without_kvm",
           {"--print-queries", "--tag=xfstests-xfs", "--sizes=small"}));
  cases.push_back(
      Make("print_queries_static_analyzer_tag",
           {"--print-queries", "--tag=llvm_static_analyzer", "--sizes=small"}));
  cases.push_back(Make("print_queries_include_manual",
                       {"--print-queries", "--tag=sibylfs_full",
                        "--include-manual", "--sizes=enormous"}));
  // The weekly sibylfs-weekly job's deal: the 32 sibylfs_full tests over four
  // shards, four dcfs shards and four bare-backing ones each (their weights
  // are in ci_test_weights.h; at the default weight the natives would all go
  // to shards 0 and 2).
  for (int shard = 0; shard < kSibylfsJobShards; ++shard) {
    cases.push_back(Make(
        absl::StrCat("tag_sibylfs_full_deal_", shard),
        {"--tag=sibylfs_full", "--include-manual", "--sizes=enormous",
         absl::StrCat("--shard=", shard, "/", kSibylfsJobShards), "--list"},
        true));
    std::vector<std::string> labels;
    for (int n = 0; n < kSibylfsTestShards; ++n) {
      labels.push_back(absl::StrCat("//test/qemu:sibylfs_full_", n, "_test"));
      labels.push_back(
          absl::StrCat("//test/qemu:sibylfs_full_", n, "_native_test"));
    }
    cases.back().canned.labels_of_size = {{"enormous", labels}};
    cases.back().canned.incompatible.clear();
  }
  cases.push_back(Make("targets",
                       {"--targets=//t:all_manual,-//t:slow", "--config=asan"},
                       false, "ci-profile/job.json.gz"));
  cases.push_back(Make("targets_fail", {"--targets=//t:all_manual"}));
  cases.back().canned.test_status = kTestExit;
  cases.push_back(
      Make("print_queries_no_sizes", {"--print-queries", "--sizes="}));
  cases.push_back(Make("whole_suite_without_kvm", {"--config=fast"}));
  cases.push_back(Make("whole_suite_with_kvm",
                       {"--config=fast", "--test_timeout=60", "--define=a=b",
                        "--test_output=errors"},
                       true));
  cases.push_back(Make("whole_suite_asan_without_kvm", {"--config=asan"}));
  cases.push_back(Make("whole_suite_asan_with_kvm", {"--config=asan"}, true));
  cases.push_back(Make("whole_suite_ubsan_with_kvm", {"--config=ubsan"}, true));
  cases.push_back(Make("whole_suite_msan_with_kvm", {"--config=msan"}, true));
  cases.push_back(Make("whole_suite_tsan_with_kvm", {"--config=tsan"}, true));
  cases.push_back(Make("whole_suite_ubsan_weekly_with_kvm",
                       {"--config=ubsan", "--weekly"}, true));
  cases.push_back(Make("whole_suite_list_with_kvm", {"--list"}, true));
  cases.push_back(
      Make("whole_suite_list_without_kvm", {"--list", "--config=asan"}));
  cases.push_back(
      Make("shard_list",
           {"--shard=1/3", "--sizes=large,enormous", "--list", "--config=fast"},
           true));
  cases.push_back(Make("shard_run",
                       {"--shard=0/3", "--config=fast", "--test_tag_filters=x"},
                       true));
  cases.push_back(
      Make("shard_run_without_kvm", {"--shard=0/2", "--sizes=large,enormous"}));
  cases.push_back(Make("shard_run_with_profile", {"--shard=2/3"}, true,
                       "ci-profile/job-2.json.gz"));
  cases.push_back(
      Make("whole_suite_with_profile", {"--config=fast"}, true, "job.json.gz"));
  cases.push_back(Make("shard_list_asan_without_kvm",
                       {"--shard=0/1", "--config=asan", "--list"}));
  cases.push_back(
      Make("weekly_list", {"--weekly", "--config=asan", "--list"}, true));
  cases.push_back(Make("weekly_without_matching_tests",
                       {"--weekly", "--sizes=small"}, true));
  cases.push_back(Make("tag_xfstests_without_kvm_runs_nothing",
                       {"--tag=xfstests-ext4", "--sizes=large"}));
  cases.push_back(
      Make("tag_xfstests_with_kvm",
           {"--tag=xfstests-ext4", "--sizes=large", "--config=fast"}, true));
  cases.push_back(Make("tag_xfstests_list_without_kvm",
                       {"--tag=xfstests-xfs", "--sizes=large", "--list"}));
  cases.push_back(
      Make("shard_beyond_targets", {"--shard=4/5", "--sizes=small"}, true));
  cases.push_back(
      Make("query_fails", {"--shard=0/1", "--sizes=small,medium"}, true));
  cases.back().canned.query_status_of_size["medium"] = kQueryExit;
  cases.push_back(
      Make("cquery_fails", {"--shard=0/1", "--sizes=small,medium"}, true));
  cases.back().canned.cquery_fails_for = {"//m:medium_1"};
  cases.push_back(
      Make("listing_is_empty", {"--shard=0/1", "--sizes=medium"}, true));
  cases.back().canned.labels_of_size["medium"] = {};
  cases.push_back(
      Make("listing_all_incompatible", {"--shard=0/1", "--sizes=small"}, true));
  cases.back().canned.incompatible = {"//a:small_1", "//a:small_2"};
  cases.push_back(Make("listing_empty_by_exclusion",
                       {"--shard=0/1", "--sizes=large", "--tag=nfs"}));
  cases.back().canned.labels_of_size["large"] = {
      "//test/qemu:pjdfstest_rename_test_xfs"};
  cases.push_back(Make("size_with_blank_listing_is_skipped",
                       {"--shard=0/1", "--sizes=medium,small"}, true));
  cases.back().canned.labels_of_size["medium"] = {};
  cases.push_back(Make("test_fails_logs_are_kept",
                       {"--config=fast", "--test_output=errors"}, true));
  cases.back().canned.test_status = kTestExit;
  cases.push_back(Make("test_fails_without_arguments", {}, true));
  cases.back().canned.test_status = kOtherTestExit;
  cases.push_back(Make("shard_run_fails",
                       {"--shard=1/2", "--sizes=large", "--define=k=v"}, true));
  cases.back().canned.test_status = kShardTestExit;
  cases.push_back(Make("shard_is_no_fraction", {"--shard=3"}, true));
  cases.push_back(Make("shard_index_past_count", {"--shard=3/3"}, true));
  cases.push_back(Make("shard_count_zero", {"--shard=0/0"}, true));
  cases.push_back(Make("shard_not_numbers", {"--shard=a/b"}, true));
  cases.push_back(Make("size_unknown_to_the_dealer",
                       {"--shard=0/1", "--sizes=sm.*"}, true));
  cases.back().canned.labels_of_size["sm.*"] = {"//a:small_1"};
  cases.push_back(Make("duplicate_labels_are_dealt_once",
                       {"--shard=0/1", "--sizes=small"}, true));
  cases.back().canned.labels_of_size["small"] = {"//a:small_1", "//a:small_2",
                                                 "//a:small_1"};
  cases.push_back(Make("last_flag_wins",
                       {"--shard=1/2", "--shard=0/2", "--sizes=small",
                        "--sizes=medium,small", "--list"},
                       true));
  cases.push_back(Make(
      "tag_static_analyzer_runs_the_tagged_tests",
      {"--tag=llvm_static_analyzer", "--sizes=small", "--disk_cache=/cache"}));
  cases.push_back(Make("untagged_analyzer_dependents_are_refused",
                       {"--config=fast"}, true));
  cases.back().canned.analyzer_rounds = {
      {"//x:extract_fuse_table", "//x:extract_fuse_table_test"}};
  cases.push_back(
      Make("untagged_analyzer_chain_is_named_whole", {"--config=fast"}, true));
  cases.back().canned.analyzer_rounds = {{"//x:extract_fuse_table"},
                                         {"//x:extract_fuse_table_test"}};
  // The files a tagged rule generates carry no tag, and are not named...
  cases.push_back(
      Make("files_of_a_tagged_rule_are_no_refusal", {"--config=fast"}, true));
  cases.back().canned.analyzer_rounds = {{"generated file //x:rows.txt"}};
  // ... but an untagged rule that reads one is.
  cases.push_back(Make("untagged_reader_of_a_tagged_rules_file_is_named",
                       {"--config=fast"}, true));
  cases.back().canned.analyzer_rounds = {{"generated file //x:rows.txt"},
                                         {"//x:reads_rows"}};
  cases.push_back(Make("untagged_analyzer_dependents_refuse_a_listing",
                       {"--shard=0/1", "--sizes=small", "--list"}, true));
  cases.back().canned.analyzer_rounds = {{"//x:extract_fuse_table"}};
  cases.push_back(Make(
      "untagged_analyzer_dependents_ignored_for_the_tag",
      {"--tag=llvm_static_analyzer", "--sizes=small", "--disk_cache=/cache"}));
  cases.back().canned.analyzer_rounds = {{"//x:extract_fuse_table"}};
  cases.push_back(
      Make("analyzer_query_fails", {"--shard=0/1", "--sizes=small"}, true));
  cases.back().canned.analyzer_query_status = kQueryExit;
  cases.push_back(Make("tag_and_shard_list",
                       {"--tag=nfs", "--shard=0/2", "--sizes=large", "--list"},
                       true));
  return cases;
}

CiReply CiGateDouble::Handle(
    std::span<const std::string> argv,
    absl::FunctionRef<absl::StatusOr<std::string>(const std::string &)>
        read_file) {
  absl::StrAppend(&log_, "call:\n");
  std::string query_file;
  for (const std::string &arg : argv) {
    std::string_view value = arg;
    if (absl::ConsumePrefix(&value, "--query_file=")) {
      query_file = std::string(value);
      absl::StrAppend(&log_, "  [--query_file=QUERY_FILE]\n");
    } else {
      absl::StrAppend(&log_, "  [", absl::CEscape(arg), "]\n");
    }
  }
  std::string contents;
  if (!query_file.empty()) {
    absl::StatusOr<std::string> read = read_file(query_file);
    contents = read.ok() ? *read : "(unreadable)";
    absl::StrAppend(&log_, "  query file: ", absl::CEscape(contents), "\n");
  }
  // Another program than tools/bazel shows in the log, which the goldens hold.
  const std::string &command = argv[kCommandIndex];
  if (command == "query") return AnyQuery(argv[kQueryExpressionIndex]);
  if (command == "cquery") return Cquery(contents);
  if (command == "test") {
    int status = canned_.test_status;
    if (!canned_.first_test_statuses.empty()) {
      status = canned_.first_test_statuses.front();
      canned_.first_test_statuses.erase(canned_.first_test_statuses.begin());
    }
    return {.exit_code = status,
            .out = "bazel test ran\n",
            .err = "bazel test said so\n"};
  }
  return {.exit_code = kUnknownCall, .err = "stand-in: not a call it knows\n"};
}

// A `bazel query`: for the dependents of the analyzer, or of the tests of a
// size.
CiReply CiGateDouble::AnyQuery(std::string_view expression) {
  return absl::StartsWith(expression, "rdeps(") ? AnalyzerDependents()
                                                : Query(expression);
}

// `bazel query` of the untagged targets that depend on the analyzer's library.
CiReply CiGateDouble::AnalyzerDependents() {
  if (canned_.analyzer_query_status != 0) {
    return {.exit_code = canned_.analyzer_query_status,
            .err = "ERROR: rdeps query failed (stand-in)\n"};
  }
  CiReply reply;
  if (analyzer_round_ >= canned_.analyzer_rounds.size()) return reply;
  for (const std::string &one : canned_.analyzer_rounds[analyzer_round_++]) {
    // --output=label_kind; a label alone stands for a rule's.
    absl::StrAppend(&reply.out,
                    absl::StartsWith(one, "//") ? "cc_library rule " : "", one,
                    "\n");
  }
  return reply;
}

// `bazel query` of the tests of one size: the labels of that size.
CiReply CiGateDouble::Query(std::string_view expression) const {
  absl::ConsumePrefix(&expression, "attr(size, '^");
  std::string size(expression.substr(0, expression.find("$'")));
  auto status = canned_.query_status_of_size.find(size);
  if (status != canned_.query_status_of_size.end() && status->second != 0) {
    return {.exit_code = status->second,
            .err = "ERROR: query failed (stand-in)\n"};
  }
  CiReply reply;
  auto labels = canned_.labels_of_size.find(size);
  if (labels == canned_.labels_of_size.end()) return reply;
  for (const std::string &label : labels->second) {
    absl::StrAppend(&reply.out, label, "\n");
  }
  return reply;
}

// `bazel cquery` of the labels of a query file `set(LABEL ...)`: the
// expression prints '' for an incompatible target, and the label of one in
// the main repository with its canonical `@@` prefix.
CiReply CiGateDouble::Cquery(std::string_view query_file) const {
  absl::ConsumePrefix(&query_file, "set(");
  std::string_view labels = query_file.substr(0, query_file.rfind(')'));
  CiReply reply;
  for (std::string_view label :
       absl::StrSplit(labels, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (canned_.cquery_fails_for.contains(std::string(label))) {
      reply.out.clear();
      reply.exit_code = kCqueryExit;
      reply.err = "ERROR: cquery failed (stand-in)\n";
      return reply;
    }
    if (canned_.incompatible.contains(std::string(label))) {
      absl::StrAppend(&reply.out, "\n");
    } else {
      absl::StrAppend(&reply.out, "@@", label, "\n");
    }
  }
  return reply;
}

std::string CiGolden(const CiCase &test_case, const CiOutcome &outcome) {
  return absl::StrCat(
      "args: ", Bracketed(test_case.args), "\n",
      "DCFS_CI_KVM: ", test_case.kvm ? "1" : "unset", "\n", "DCFS_CI_PROFILE: ",
      test_case.profile.empty() ? "unset" : test_case.profile, "\n",
      "exit status: ", outcome.exit_code, "\n", "profile directory made: ",
      outcome.made_directory.empty() ? "none" : outcome.made_directory, "\n",
      "== standard output ==\n", outcome.out,
      "== standard output and error, in the order written ==\n", outcome.output,
      "== calls ==\n", outcome.calls);
}

}  // namespace dcfs
