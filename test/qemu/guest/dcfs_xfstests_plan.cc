// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/dcfs_xfstests_plan.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "test/qemu/guest/xfstests.h"
#include "test/qemu/guest/xfstests_lists.h"

namespace dcfs {
namespace {

using Ids = absl::btree_set<std::string>;

Ids ListedIds(std::string_view cmdline, std::string_view name) {
  return absl::StrSplit(CommandLineWord(cmdline, name), ',', absl::SkipEmpty());
}

absl::StatusOr<int> Number(std::string_view cmdline, std::string_view name) {
  std::string_view word = CommandLineWord(cmdline, name);
  int number = 0;
  if (!absl::SimpleAtoi(word, &number) || number < 1) {
    return InvalidArgumentErrorBuilder()
           << name << "= is not a positive number: '" << word << "'";
  }
  return number;
}

// The entries of the list that all file systems share and of `fstype`'s.
absl::StatusOr<std::vector<XfstestsEntry>> SharedAndOwn(
    XfstestsListReader read, std::string_view kind, std::string_view fstype) {
  ASSIGN_OR_RETURN(std::string shared, read(absl::StrCat("xfstests.", kind)));
  ASSIGN_OR_RETURN(std::string own,
                   read(absl::StrCat("xfstests.", fstype, ".", kind)));
  return XfstestsEntries(absl::StrCat(shared, "\n", own));
}

// The tests of `not_run` whose reason, in this kind of guest, matches one of
// the expressions of `patterns`, one a line.
absl::StatusOr<Ids> SkippedTests(std::span<const XfstestsEntry> not_run,
                                 std::string_view patterns,
                                 std::string_view guest) {
  std::vector<std::unique_ptr<RE2>> good;
  for (std::string_view line : absl::StrSplit(patterns, '\n')) {
    if (line.empty() || line.starts_with('#')) continue;
    good.push_back(std::make_unique<RE2>(line));
    if (!good.back()->ok()) {
      return InvalidArgumentErrorBuilder()
             << "xfstests.skipped_reasons: " << good.back()->error();
    }
  }
  Ids skipped;
  for (const auto &[id, listed] : not_run) {
    std::optional<std::string_view> reason = XfstestsReasonIn(listed, guest);
    if (!reason.has_value()) continue;
    if (absl::c_any_of(good, [&](const std::unique_ptr<RE2> &pattern) {
          return RE2::PartialMatch(*reason, *pattern);
        })) {
      skipped.insert(id);
    }
  }
  return skipped;
}

// The tests of `ids` at the positions of shard `shard` of `shards`.
absl::StatusOr<std::vector<std::string>> ShardByPosition(
    std::span<const std::string> ids, int shard, int shards) {
  if (shard > shards) {
    return InvalidArgumentErrorBuilder()
           << "no shard " << shard << " of " << shards;
  }
  std::vector<std::string> kept;
  for (size_t at = static_cast<size_t>(shard) - 1; at < ids.size();
       at += static_cast<size_t>(shards)) {
    kept.push_back(ids[at]);
  }
  return kept;
}

// The guest's part of `ids`, the tests of its set.
absl::StatusOr<std::vector<std::string>> GuestsPart(
    std::string_view cmdline, std::vector<std::string> ids, bool slow,
    const Ids &heavy) {
  if (std::string one(CommandLineWord(cmdline, "xfstests_one")); !one.empty()) {
    if (!heavy.contains(one) || !absl::c_linear_search(ids, one)) {
      return InvalidArgumentErrorBuilder() << "not a heavy test here: " << one;
    }
    return std::vector<std::string>{std::move(one)};
  }
  ASSIGN_OR_RETURN(int shard, Number(cmdline, "xfstests_shard"));
  ASSIGN_OR_RETURN(int shards, Number(cmdline, "xfstests_shards"));
  ASSIGN_OR_RETURN(std::vector<std::string> part,
                   slow ? ShardByPosition(ids, shard, shards)
                        : XfstestsShard(ids, shard, shards));
  // After the division: a heavy test of the slow set keeps its position.
  std::erase_if(part,
                [&](const std::string &id) { return heavy.contains(id); });
  return part;
}

absl::Status AsListed(const DcfsXfstestsPlan &plan,
                      std::span<const XfstestsResult> results,
                      std::string_view guest) {
  std::vector<std::string> differences =
      XfstestsUnexpected(plan.lists, plan.ids, results, guest);
  if (differences.empty()) return absl::OkStatus();
  return FailedPreconditionErrorBuilder() << absl::StrJoin(differences, "; ");
}

absl::Status NoOutOfBandChange(std::span<const std::string> log) {
  std::vector<std::string> warnings;
  absl::c_copy_if(log, std::back_inserter(warnings), [](const std::string &m) {
    return absl::StrContains(m, "out-of-band");
  });
  if (warnings.empty()) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << "dcfs saw changes of others: " << absl::StrJoin(warnings, "; ");
}

}  // namespace

absl::Status DcfsXfstestsVerdict(
    const DcfsXfstestsPlan &plan,
    const absl::StatusOr<std::vector<XfstestsResult>> &results,
    const absl::Status &ended,
    const absl::StatusOr<std::vector<std::string>> &log,
    std::string_view guest) {
  RETURN_IF_ERROR(results.status());
  if (plan.judged) RETURN_IF_ERROR(AsListed(plan, *results, guest));
  RETURN_IF_ERROR(ended);
  RETURN_IF_ERROR(log.status());
  return plan.judged ? NoOutOfBandChange(*log) : absl::OkStatus();
}

std::string_view CommandLineWord(std::string_view cmdline,
                                 std::string_view name) {
  std::string_view value;
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&word, name) && absl::ConsumePrefix(&word, "=")) {
      value = word;
    }
  }
  return value;
}

absl::StatusOr<DcfsXfstestsPlan> PlanDcfsXfstests(std::string_view cmdline,
                                                  std::string_view fstype,
                                                  std::string_view guest,
                                                  XfstestsListReader read) {
  bool slow = CommandLineWord(cmdline, "xfstests_set") == "slow";
  std::string set =
      absl::StrCat(slow ? "xfstests.slow." : "xfstests.", fstype, ".");
  ASSIGN_OR_RETURN(std::string failures,
                   read(absl::StrCat(set, "expected_failures")));
  ASSIGN_OR_RETURN(std::string not_run, read(absl::StrCat(set, "notrun")));
  ASSIGN_OR_RETURN(std::vector<XfstestsEntry> excluded,
                   SharedAndOwn(read, "excluded", fstype));
  ASSIGN_OR_RETURN(std::vector<XfstestsEntry> slow_tests,
                   SharedAndOwn(read, "slow", fstype));
  ASSIGN_OR_RETURN(std::string groups, read("group.list"));

  std::vector<std::string> selected;
  if (slow) {
    for (const XfstestsEntry &test : slow_tests) selected.push_back(test.id);
  } else {
    excluded.insert(excluded.end(), slow_tests.begin(), slow_tests.end());
    selected = XfstestsInGroup(groups, "auto", excluded);
  }
  XfstestsLists lists = {.expected_failures = XfstestsEntries(failures),
                         .not_run = XfstestsEntries(not_run),
                         .excluded = std::move(excluded)};
  std::vector<std::string> problems =
      XfstestsListProblems(groups, lists, selected);
  if (!problems.empty()) {
    return FailedPreconditionErrorBuilder()
           << "the lists of " << fstype << ":\n"
           << absl::StrJoin(problems, "\n");
  }

  std::string mkfs_word = absl::StrCat("dcfs_", fstype, "_mkfs");
  std::vector<std::string> mkfs_options = absl::StrSplit(
      CommandLineWord(cmdline, mkfs_word), ',', absl::SkipEmpty());
  // mkfs.xfs leaves out by default what the harness's disks have.
  if (fstype == "xfs" && mkfs_options.empty()) {
    return InvalidArgumentErrorBuilder() << "no " << mkfs_word << "= word";
  }
  bool native = CommandLineWord(cmdline, "xfstests_native") == "1";
  size_t batch = kXfstestsBatch;
  if (!CommandLineWord(cmdline, "xfstests_batch").empty()) {
    ASSIGN_OR_RETURN(int asked, Number(cmdline, "xfstests_batch"));
    batch = static_cast<size_t>(asked);
  }
  // `check` sorts its tests, and runs one that it is given twice once.
  if (Ids asked = ListedIds(cmdline, "xfstests_run"); !asked.empty()) {
    bool judged = CommandLineWord(cmdline, "xfstests_gate") == "1";
    return DcfsXfstestsPlan{.ids = {asked.begin(), asked.end()},
                            .lists = std::move(lists),
                            .judged = judged && !native,
                            .native = native,
                            .batch = batch,
                            .mkfs_options = std::move(mkfs_options)};
  }

  bool only_skipped = CommandLineWord(cmdline, "xfstests_notrun") == "1";
  if (!slow) {
    ASSIGN_OR_RETURN(std::string patterns, read("xfstests.skipped_reasons"));
    ASSIGN_OR_RETURN(Ids skipped, SkippedTests(lists.not_run, patterns, guest));
    std::erase_if(selected, [&](const std::string &id) {
      return skipped.contains(id) != only_skipped;
    });
  }
  Ids heavy = only_skipped ? Ids() : ListedIds(cmdline, "xfstests_heavy");
  ASSIGN_OR_RETURN(std::vector<std::string> ids,
                   GuestsPart(cmdline, std::move(selected), slow, heavy));
  return DcfsXfstestsPlan{.ids = std::move(ids),
                          .lists = std::move(lists),
                          .judged = !native,
                          .native = native,
                          .batch = batch,
                          .mkfs_options = std::move(mkfs_options)};
}

std::vector<std::span<const std::string>> Batches(
    const DcfsXfstestsPlan &plan) {
  // Makes a file system of every kind on the scratch disk.
  constexpr std::string_view kWritesTheDisk = "generic/740";
  std::vector<std::span<const std::string>> batches;
  std::span<const std::string> left = plan.ids;
  while (!left.empty()) {
    size_t size = std::min(plan.batch, left.size());
    if (plan.native) {
      std::span<const std::string> batch = left.first(size);
      auto last = std::ranges::find(batch, kWritesTheDisk);
      if (last != batch.end()) {
        size = static_cast<size_t>(last - batch.begin()) + 1;
      }
    }
    batches.push_back(left.first(size));
    left = left.subspan(size);
  }
  return batches;
}

XfstestsCost XfstestsCost::Since(const XfstestsCost &before) const {
  XfstestsCost cost = {.seconds = seconds - before.seconds,
                       .cpu_usec = cpu_usec - before.cpu_usec};
  for (size_t i = 0; i < disks.size(); ++i) {
    cost.disks[i] = disks[i] - before.disks[i];
  }
  return cost;
}

std::string XfstestsCostLine(const XfstestsResult &result,
                             const XfstestsCost &cost) {
  constexpr std::array<std::string_view, 4> kStatus = {"pass", "fail", "notrun",
                                                       "fail"};
  constexpr double kUsecPerSecond = 1e6;
  auto [reads, writes, sectors_read, sectors_written, flushes] = cost.disks;
  std::string line = absl::StrFormat(
      "xfstests: %s %s %ds dcfs-cpu=%.3fs reads=%d writes=%d sectors_read=%d "
      "sectors_written=%d flushes=%d",
      result.id, kStatus[static_cast<size_t>(result.outcome)], cost.seconds,
      static_cast<double>(cost.cpu_usec) / kUsecPerSecond, reads, writes,
      sectors_read, sectors_written, flushes);
  if (result.detail.empty()) return line;
  return absl::StrCat(line,
                      result.outcome == XfstestsOutcome::kNotRun ? ": " : "\n",
                      result.detail);
}

}  // namespace dcfs
