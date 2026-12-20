// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/daemon_costs.h"

#include <fcntl.h>
// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers)
#include <stdlib.h>

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"

namespace dcfs {
namespace {

constexpr std::string_view kTestutil = "/test/data/testutil";

// The value of `key` in the counters file `text`; NotFound if it has none.
absl::StatusOr<uint64_t> Counter(std::string_view text, std::string_view key) {
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::pair<std::string_view, std::string_view> kv =
        absl::StrSplit(line, ' ');
    uint64_t value = 0;
    if (kv.first == key && absl::SimpleAtoi(kv.second, &value)) return value;
  }
  return absl::NotFoundError(absl::StrCat("no counter ", key));
}

// Waits, with no timer, until every request the daemon has been sent has been
// counted: the checking daemon is single-threaded and writes its counters
// after each request, in request order, and a STATFS (which the kernel never
// answers from a cache) is the last one (kernel_facts_fuse_test.cc does the
// same).
absl::Status Barrier(const DaemonCounters &daemon) {
  uint64_t done = 0;
  // No file yet: the daemon has ended no request, so no STATFS.
  if (absl::StatusOr<std::string> text = ReadFileToString(daemon.counters);
      text.ok()) {
    done = Counter(*text, "ended.STATFS").value_or(0);
  }
  ASSIGN_OR_RETURN(
      FileDescriptor root,
      BackingOpenat(DirFd::Cwd(), daemon.mount, O_PATH | O_DIRECTORY));
  RETURN_IF_ERROR(BackingFstatfs(root).status());
  return RunCommand({std::string(kTestutil), "waitcount", daemon.counters,
                     absl::StrCat("ended.STATFS>=", done + 1), "--",
                     absl::StrCat(daemon.pid)});
}

// The daemon's costs so far, after a barrier.
absl::StatusOr<Costs> CostCounts(const DaemonCounters &daemon) {
  RETURN_IF_ERROR(Barrier(daemon));
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(daemon.counters));
  Costs counts;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::pair<std::string_view, std::string_view> kv =
        absl::StrSplit(line, ' ');
    uint64_t value = 0;
    if (((absl::StartsWith(kv.first, "request.") &&
          kv.first != "request.STATFS") ||
         kv.first == kBackingCalls) &&
        absl::SimpleAtoi(kv.second, &value)) {
      counts.emplace(kv.first, value);
    }
  }
  return counts;
}

// The costs that are not zero, of what the daemon did between two readings.
Costs Delta(const Costs &from, const Costs &to) {
  Costs made;
  for (const auto &[kind, count] : to) {
    auto was = from.find(kind);
    uint64_t delta = count - (was == from.end() ? 0 : was->second);
    if (delta != 0) made.emplace(kind, delta);
  }
  return made;
}

}  // namespace

Costs WithoutForgets(Costs costs) {
  std::erase_if(costs, [](const auto &cost) {
    return absl::StrContains(absl::AsciiStrToLower(cost.first), "forget");
  });
  return costs;
}

absl::Status WaitForReleases(const DaemonCounters &daemon) {
  // An empty "before": every handle since the daemon started.
  std::string none = absl::StrCat(daemon.counters, ".none");
  RETURN_IF_ERROR(WriteStringToFile(none, ""));
  return RunCommand({std::string(kTestutil), "waithandles", daemon.counters,
                     none, "--", absl::StrCat(daemon.pid)});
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

absl::StatusOr<Costs> CostsOf(const DaemonCounters &daemon,
                              absl::FunctionRef<absl::Status()> fn) {
  ASSIGN_OR_RETURN(Costs before, CostCounts(daemon));
  RETURN_IF_ERROR(fn());
  ASSIGN_OR_RETURN(Costs after, CostCounts(daemon));
  ASSIGN_OR_RETURN(Costs idle, CostCounts(daemon));
  Costs made = Delta(before, after);
  Costs barrier = Delta(after, idle);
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
