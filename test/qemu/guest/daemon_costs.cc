// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/daemon_costs.h"

// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers)
#include <stdlib.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"

namespace dcfs {
namespace {

constexpr std::string_view kTestutil = "/test/data/testutil";

// The daemon's costs so far, after a barrier.
absl::StatusOr<Costs> CostCounts(const DaemonCounters &daemon) {
  RETURN_IF_ERROR(Barrier(daemon));
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(daemon.counters));
  return CostsIn(text);
}

}  // namespace

absl::StatusOr<bool> CountsAreJudged() {
  ASSIGN_OR_RETURN(auto environment, ReadEnvironment());
  return kDaemonCounts && !environment.contains("DCFS_COVERAGE");
}

absl::Status Barrier(const DaemonCounters &daemon) {
  return RunCommand({std::string(kTestutil), "barrier", daemon.counters,
                     daemon.mount, "--", absl::StrCat(daemon.pid)});
}

absl::StatusOr<Costs> CostsIn(std::string_view text) {
  Costs counts;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::pair<std::string_view, std::string_view> kv =
        absl::StrSplit(line, ' ');
    bool request =
        absl::StartsWith(kv.first, "request.") && kv.first != "request.STATFS";
    if (!request && kv.first != kBackingCalls) continue;
    uint64_t value = 0;
    if (!absl::SimpleAtoi(kv.second, &value)) {
      return InvalidArgumentErrorBuilder()
             << "a counter that is no number: " << line;
    }
    counts.emplace(kv.first, value);
  }
  if (!counts.contains(kBackingCalls) || counts.size() == 1) {
    return NotFoundErrorBuilder()
           << "no backing calls or no requests among the counters: " << text;
  }
  return counts;
}

absl::StatusOr<Costs> Delta(const Costs &from, const Costs &to) {
  Costs made;
  for (const auto &[kind, count] : to) {
    auto was = from.find(kind);
    if (was == from.end()) {
      return NotFoundErrorBuilder()
             << kind << " is absent from the first reading";
    }
    if (count != was->second) made.emplace(kind, count - was->second);
  }
  for (const auto &[kind, count] : from) {
    if (!to.contains(kind)) {
      return NotFoundErrorBuilder()
             << kind << " is absent from the second reading";
    }
  }
  return made;
}

Costs WithoutForgets(Costs costs) {
  absl::erase_if(costs, [](const auto &cost) {
    return absl::StrContains(absl::AsciiStrToLower(cost.first), "forget");
  });
  return costs;
}

absl::Status WaitForReleases(const DaemonCounters &daemon) {
  // /dev/null as "before": every handle since the daemon started.
  return RunCommand({std::string(kTestutil), "waithandles", daemon.counters,
                     "/dev/null", "--", absl::StrCat(daemon.pid)});
}

absl::Status WaitForForgets(const DaemonCounters &daemon) {
  return RunCommand({std::string(kTestutil), "waitcount", daemon.counters,
                     "lookup_nodes-0==root_lookups-0", "--",
                     absl::StrCat(daemon.pid)});
}

absl::Status CountInto(const std::string &counters) {
  // NOLINTBEGIN(concurrency-mt-unsafe): the tests that start daemons are
  // single-threaded
  if (::setenv("DCFS_COUNTERS_FILE", counters.c_str(), 1) != 0) {
    return absl::InternalError("setenv DCFS_COUNTERS_FILE");
  }
  // NOLINTEND(concurrency-mt-unsafe)
  return absl::OkStatus();
}

absl::Status QueuedForgetsRead(const DaemonCounters &daemon) {
  for (int i = 0; i < kForgetBarriers; ++i) RETURN_IF_ERROR(Barrier(daemon));
  return absl::OkStatus();
}

absl::Status ForgetsRead(std::string_view mountpoint) {
  for (int i = 0; i < kForgetBarriers; ++i) {
    RETURN_IF_ERROR(syscalls::statfs(mountpoint).status());
  }
  return absl::OkStatus();
}

absl::StatusOr<int64_t> CounterIn(std::string_view text,
                                  std::string_view name) {
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::pair<std::string_view, std::string_view> kv =
        absl::StrSplit(line, ' ');
    int64_t value = 0;
    if (kv.first == name && absl::SimpleAtoi(kv.second, &value)) return value;
  }
  return NotFoundErrorBuilder() << "no " << name << " among the counters";
}

absl::StatusOr<int64_t> Counter(const DaemonCounters &daemon,
                                std::string_view name) {
  RETURN_IF_ERROR(Barrier(daemon));
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(daemon.counters));
  RETURN_IF_ERROR(CounterIn(text, name).status()) << "in " << daemon.counters;
  return CounterIn(text, name);
}

absl::StatusOr<int64_t> LookupNodes(const DaemonCounters &daemon) {
  return Counter(daemon, "lookup_nodes");
}

absl::StatusOr<Costs> CostsOf(const DaemonCounters &daemon,
                              absl::FunctionRef<absl::Status()> fn) {
  ASSIGN_OR_RETURN(Costs before, CostCounts(daemon));
  RETURN_IF_ERROR(fn());
  ASSIGN_OR_RETURN(Costs after, CostCounts(daemon));
  ASSIGN_OR_RETURN(Costs idle, CostCounts(daemon));
  ASSIGN_OR_RETURN(Costs made, Delta(before, after));
  ASSIGN_OR_RETURN(Costs barrier, Delta(after, idle));
  if (auto it = barrier.find(kBackingCalls); it != barrier.end()) {
    auto calls = made.find(kBackingCalls);
    if (calls == made.end() || calls->second < it->second) {
      return absl::InternalError(
          absl::StrCat("the barrier alone made ", it->second,
                       " backing calls, more than the measurement with it"));
    }
    calls->second -= it->second;
    if (calls->second == 0) made.erase(calls);
  }
  return made;
}

}  // namespace dcfs
