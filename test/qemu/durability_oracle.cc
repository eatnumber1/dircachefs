// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/durability_oracle.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "test/qemu/crash_epochs.h"
#include "test/qemu/judge_summary.h"

namespace dcfs {
namespace {

// https://www.sqlite.org/fileformat2.html#walformat: "The WAL header is 32
// bytes in size".
constexpr int64_t kWalHeader = 32;

// A call as strace -f prints it: "<pid> <name>(<arguments>) = <result>".
struct Call {
  std::string_view name;
  std::string_view arguments;
  std::string_view result;
};

Call CallIn(std::string_view line) {
  Call call;
  std::string_view::size_type open = line.find('(');
  std::string_view::size_type close = line.rfind(')');
  if (open == std::string_view::npos || close == std::string_view::npos) {
    return call;
  }
  std::vector<std::string_view> before =
      absl::StrSplit(line.substr(0, open), ' ', absl::SkipEmpty());
  if (!before.empty()) call.name = before.back();
  call.arguments = line.substr(open + 1, close - open - 1);
  call.result = line.substr(close + 1);
  absl::ConsumePrefix(&call.result, " ");
  call.result = absl::StripLeadingAsciiWhitespace(call.result);
  absl::ConsumePrefix(&call.result, "= ");
  return call;
}

// The bytes that a pwrite64 wrote.
struct Written {
  int64_t from = 0;
  int64_t to = 0;
};

std::optional<Written> WrittenBy(const Call &call) {
  int64_t size = 0;
  int64_t offset = 0;
  std::vector<std::string_view> arguments =
      absl::StrSplit(call.arguments, ", ");
  if (call.name != "pwrite64" || !absl::SimpleAtoi(call.result, &size) ||
      size < 0 || !absl::SimpleAtoi(arguments.back(), &offset)) {
    return std::nullopt;
  }
  return Written{.from = offset, .to = offset + size};
}

}  // namespace

absl::StatusOr<std::vector<WalSync>> WalSyncsIn(
    std::string_view strace, std::string_view wal,
    std::span<const int64_t> commit_ends) {
  std::string file = absl::StrCat(wal, ">");
  std::vector<WalSync> syncs;
  int64_t end = 0;
  for (std::string_view line : absl::StrSplit(strace, '\n')) {
    if (!absl::StrContains(line, file)) continue;
    if (absl::StrContains(line, "<unfinished ...>")) {
      return InternalErrorBuilder() << "a call in two halves: " << line;
    }
    Call call = CallIn(line);
    if (std::optional<Written> written = WrittenBy(call)) {
      // The header is written first when the WAL starts again.
      if (written->from == 0) {
        end = 0;
        syncs.clear();
      }
      end = std::max(end, written->to);
      continue;
    }
    if ((call.name != "fsync" && call.name != "fdatasync") ||
        call.result != "0" || end == kWalHeader) {
      continue;
    }
    auto after = absl::c_upper_bound(commit_ends, end);
    int64_t commit = after - commit_ends.begin();
    syncs.push_back(
        {.commit = commit, .exact = commit > 0 && *std::prev(after) == end});
  }
  return syncs;
}

namespace {

// Takes the fsyncs of the operation that `before` and `after` surround off the
// front of `syncs`, and says what is wrong with them, or nothing. `last` is
// the last commit that they made durable.
std::string TakeSyncs(const OperationRecord &before,
                      const OperationRecord &after,
                      std::span<const WalSync> &syncs, int64_t &last) {
  int64_t synced = after.synced_transactions - before.synced_transactions;
  auto wanted = static_cast<size_t>(synced + after.durable_points -
                                    before.durable_points);
  std::span<const WalSync> taken = syncs.first(std::min(wanted, syncs.size()));
  syncs = syncs.subspan(taken.size());
  std::string wrong;
  for (const WalSync &sync : taken) {
    // A durable point with no commit of its own is of the one before it.
    if (sync.commit < before.commits || sync.commit > after.commits) {
      absl::StrAppend(&wrong, " an fsync of commit ", sync.commit, ",");
    }
    last = std::max(last, sync.commit);
  }
  if (synced > 0 && last <= before.commits) {
    absl::StrAppend(&wrong, " no fsync of a commit of its own,");
  }
  if (taken.size() == wanted && wrong.empty()) return "";
  return absl::StrCat(after.name, ", commits ", before.commits, " to ",
                      after.commits, ":", wrong, " ", wanted,
                      " synced transactions and durable points and ",
                      taken.size(), " fsyncs of the WAL");
}

}  // namespace

SyncedOperations MatchSyncs(std::span<const OperationRecord> operations,
                            std::span<const WalSync> syncs) {
  SyncedOperations matched = {
      .commits = std::vector<int64_t>(operations.size()), .mismatches = {}};
  if (operations.empty()) return matched;
  auto first = absl::c_find_if(syncs, [&](const WalSync &sync) {
    return sync.commit > operations.front().commits;
  });
  std::span<const WalSync> left =
      syncs.subspan(static_cast<size_t>(first - syncs.begin()));
  for (size_t i = 1; i < operations.size(); ++i) {
    std::string wrong =
        TakeSyncs(operations[i - 1], operations[i], left, matched.commits[i]);
    if (!wrong.empty()) matched.mismatches.push_back(std::move(wrong));
  }
  if (!left.empty()) {
    matched.mismatches.push_back(
        absl::StrCat(left.size(), " fsyncs of the WAL of no operation"));
  }
  return matched;
}

std::string MarkOf(size_t i) { return absl::StrCat("op", i); }

CommitBounds BoundsOf(std::span<const LogEntry> log,
                      std::span<const OperationRecord> operations,
                      std::span<const int64_t> synced, uint64_t from,
                      uint64_t to) {
  CommitBounds bounds;
  std::optional<int64_t> upper;
  for (size_t i = 0; i < operations.size(); ++i) {
    auto mark = absl::c_find_if(log, [name = MarkOf(i)](const LogEntry &entry) {
      return entry.mark == name;
    });
    if (mark == log.end()) continue;
    if (mark->index < from) {
      bounds.lower = std::max(bounds.lower, synced[i]);
      bounds.acked = std::max(bounds.acked, operations[i].commits);
    }
    if (mark->index > to && !upper.has_value()) upper = operations[i].commits;
  }
  if (!operations.empty()) {
    bounds.upper = upper.value_or(operations.back().commits);
  }
  return bounds;
}

void ReferenceStates::Add(const std::string &database) {
  auto [state, added] =
      states_.try_emplace(database, Commits{.first = added_, .last = added_});
  state->second.last = added_;
  ++added_;
}

ReferenceStates::Verdict ReferenceStates::Judge(std::string_view database,
                                                int64_t lower) const {
  auto state = states_.find(database);
  if (state == states_.end()) return {};
  auto [first, last] = state->second;
  return {.outcome = last >= lower ? Outcome::kAllowed : Outcome::kLost,
          .first = first,
          .last = last};
}

}  // namespace dcfs
