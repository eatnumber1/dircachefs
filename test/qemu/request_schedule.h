// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The order in which a time-travel=ext guest's disk requests complete, as an
// input of the target (row F1540, step 9; docs/plan/notes/
// uml-time-travel-ext-2026-12-14.md, section 3b): rules of the form
// `order N before M`, where N and M count the requests the guest submits
// since boot, from 0, across all disks. One schedule serves every disk of a
// run, so a rule may name requests of two disks. A request with no rule keeps
// its latency and the submit order.
#ifndef TEST_QEMU_REQUEST_SCHEDULE_H_
#define TEST_QEMU_REQUEST_SCHEDULE_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Not thread-safe: the devices call it from the controller's one thread.
class RequestSchedule {
 public:
  // Rules separated by newlines or ';', each `order N before M` (decimal
  // numbers); `#` starts a comment; blank lines are skipped. InvalidArgument
  // for a rule of another shape, for N equal to M, and for rules that
  // contain a cycle (`order 1 before 2` with `order 2 before 1`): none of
  // those can hold.
  static absl::StatusOr<RequestSchedule> Parse(std::string_view text);

  // A request is submitted: its index, from 0 in submit order.
  std::uint64_t Submit() { return submitted_++; }

  // Whether a request named before `index` has not completed, so that
  // `index` must wait.
  bool Blocked(std::uint64_t index) const;

  // `index` waits (Blocked(index)); `release` runs, in Complete, once the
  // last request it waits for has completed.
  void Defer(std::uint64_t index, absl::AnyInvocable<absl::Status()> release);

  // `index` completed: runs the release of each waiting request that is no
  // longer blocked, in index order. The first error of a release.
  absl::Status Complete(std::uint64_t index);

  // How many completions are remembered: only those of a request some rule
  // names first, so a run with no rules keeps no state per request.
  std::size_t TrackedCompletions() const { return completed_.size(); }

  // One sentence for each rule that has not held at the end of a run: a
  // request still waiting, and what for (a request not yet submitted, or
  // not yet complete). Empty when every rule held.
  std::vector<std::string> Unfinished() const;

 private:
  RequestSchedule() = default;

  // M -> the N that must complete before it.
  absl::flat_hash_map<std::uint64_t, std::vector<std::uint64_t>> before_;
  // The N of some rule: the only completions that matter.
  absl::flat_hash_set<std::uint64_t> firsts_;
  absl::flat_hash_set<std::uint64_t> completed_;
  std::map<std::uint64_t, absl::AnyInvocable<absl::Status()>> waiting_;
  std::uint64_t submitted_ = 0;
};

}  // namespace dcfs

#endif  // TEST_QEMU_REQUEST_SCHEDULE_H_
