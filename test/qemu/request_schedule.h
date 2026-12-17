// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The order in which a time-travel=ext guest's disk requests complete, as an
// input of the target (row F1540, step 9; docs/plan/notes/
// uml-time-travel-ext-2026-12-14.md, section 3b): rules of the form
// `order N before M`, where N and M each name a request (request_selector.h):
// by its number among all the requests the guest submits since boot, or by
// disk, kind and ordinal. One schedule serves every disk of a run, so a rule
// may name requests of two disks. A request with no rule keeps
// its latency and the submit order.
#ifndef TEST_QEMU_REQUEST_SCHEDULE_H_
#define TEST_QEMU_REQUEST_SCHEDULE_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/request_selector.h"

namespace dcfs {

// Not thread-safe: the devices call it from the controller's one thread.
class RequestSchedule {
 public:
  // Rules separated by newlines or ';', each `order N before M`, where N and
  // M are each a RequestSelector (a number, or `disk D read|write|flush K`);
  // `#` starts a comment; blank lines are skipped. InvalidArgument for a rule
  // of another shape, an unknown kind, a disk at or past `disk_count` (when
  // the caller knows it), N equal to M, and for rules that contain a cycle
  // (`order 1 before 2` with `order 2 before 1`): none of those can hold.
  static absl::StatusOr<RequestSchedule> Parse(
      std::string_view text,
      std::optional<std::size_t> disk_count = std::nullopt);

  // A request of `kind` on `disk` is submitted: its index, from 0 in submit
  // order (the global form of a selector), and also the next of its kind on
  // that disk, counted in the guest's submission order (the kind form).
  std::uint64_t Submit(std::size_t disk, RequestKind kind);

  // FailedPrecondition if `index`, which Blocked(index) says must wait,
  // would wait for itself: a rule names it after a request that, through
  // the requests already deferred and the rules naming them, waits for it.
  // The two names of one request make this invisible to Parse: `order 0
  // before disk 0 read 0` is a cycle if request 0 is that read. A request
  // waiting for one not yet submitted is not a cycle. Call before Defer.
  absl::Status CheckNoSelfWait(std::uint64_t index) const;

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

  // The selectors a request answers to: its index, and its kind form if some
  // rule names that.
  std::vector<RequestSelector> Names(std::uint64_t index) const;
  // The index a selector means, if that request has been submitted (and, for
  // a kind form, some rule names it).
  std::optional<std::uint64_t> Resolve(const RequestSelector &selector) const;
  // A request `index` waits for, as the rule wrote it.
  struct Blocker {
    std::string selector;
    std::uint64_t index;
  };
  // The submitted, uncompleted requests `index` waits for.
  std::vector<Blocker> Blockers(std::uint64_t index) const;
  // CheckNoSelfWait's error: the way from `last`, which waits for `closing`,
  // which is `index`, back along `came_from`.
  absl::Status SelfWait(
      std::uint64_t index, std::uint64_t last,
      const absl::flat_hash_map<
          std::uint64_t, std::pair<std::uint64_t, std::string>> &came_from,
      const Blocker &closing) const;
  // The sentences of Unfinished() for the rules that make `name` wait.
  std::vector<std::string> UnfinishedFor(const RequestSelector &name) const;
  // Whether the request `selector` names has been submitted.
  bool Submitted(const RequestSelector &selector) const;

  // M -> the N that must complete before it.
  absl::flat_hash_map<RequestSelector, std::vector<RequestSelector>> before_;
  // The N of some rule: the only completions that matter.
  absl::flat_hash_set<RequestSelector> firsts_;
  absl::flat_hash_set<RequestSelector> completed_;
  // Every selector of some rule: the only kind forms worth remembering.
  absl::flat_hash_set<RequestSelector> named_;
  // Submitted requests by index -> their kind form, when named_ has it.
  absl::flat_hash_map<std::uint64_t, RequestSelector> kind_names_;
  // The same the other way: kind form -> index.
  absl::flat_hash_map<RequestSelector, std::uint64_t> kind_indices_;
  // Requests submitted so far, by disk and kind.
  std::map<std::pair<std::size_t, RequestKind>, std::uint64_t> kind_counts_;
  std::map<std::uint64_t, absl::AnyInvocable<absl::Status()>> waiting_;
  std::uint64_t submitted_ = 0;
};

}  // namespace dcfs

#endif  // TEST_QEMU_REQUEST_SCHEDULE_H_
