// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/request_schedule.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "test/qemu/request_selector.h"

namespace dcfs {
namespace {

struct Rule {
  RequestSelector first;
  RequestSelector last;
};

// `order SELECTOR before SELECTOR`; a word that is no part of that shape is a
// rule of another shape, and a selector that cannot be is its own refusal.
absl::StatusOr<Rule> ParseRule(std::string_view line,
                               std::optional<std::size_t> disk_count) {
  std::vector<std::string_view> words =
      absl::StrSplit(line, ' ', absl::SkipWhitespace());
  absl::Status shape = absl::InvalidArgumentError(absl::StrCat(
      "'", line,
      "' is not a rule of the form `order N before M` (N and M are request "
      "numbers, or `disk D read|write|flush K`)"));
  if (words.empty() || words[0] != "order") return shape;
  std::size_t at = 1;
  ASSIGN_OR_RETURN(std::optional<RequestSelector> first,
                   ParseRequestSelector(words, at, disk_count));
  if (!first.has_value() || at >= words.size() || words[at] != "before") {
    return shape;
  }
  ++at;
  ASSIGN_OR_RETURN(std::optional<RequestSelector> last,
                   ParseRequestSelector(words, at, disk_count));
  if (!last.has_value() || at != words.size()) return shape;
  if (*first == *last) {
    return absl::InvalidArgumentError(
        absl::StrCat(first->ToString(), " cannot complete before itself"));
  }
  return Rule{.first = *first, .last = *last};
}

}  // namespace

absl::StatusOr<RequestSchedule> RequestSchedule::Parse(
    std::string_view text, std::optional<std::size_t> disk_count) {
  RequestSchedule schedule;
  // The rules not yet shown to be free of a cycle: how many requests each
  // still waits for, and which wait for it.
  absl::flat_hash_map<RequestSelector, int> waits_for;
  absl::flat_hash_map<RequestSelector, std::vector<RequestSelector>> followers;
  for (std::string_view line : absl::StrSplit(text, absl::ByAnyChar("\n;"))) {
    line = line.substr(0, line.find('#'));
    if (absl::StripAsciiWhitespace(line).empty()) continue;
    ASSIGN_OR_RETURN(Rule rule, ParseRule(line, disk_count));
    schedule.before_[rule.last].push_back(rule.first);
    schedule.firsts_.insert(rule.first);
    schedule.named_.insert(rule.first);
    schedule.named_.insert(rule.last);
    ++waits_for[rule.last];
    waits_for.try_emplace(rule.first, 0);
    followers[rule.first].push_back(rule.last);
  }
  // Peel the requests that wait for nothing; what is left is a cycle.
  std::vector<RequestSelector> free;
  for (const auto &[request, count] : waits_for) {
    if (count == 0) free.push_back(request);
  }
  std::size_t peeled = 0;
  while (!free.empty()) {
    RequestSelector request = free.back();
    free.pop_back();
    ++peeled;
    for (const RequestSelector &follower : followers[request]) {
      if (--waits_for[follower] == 0) free.push_back(follower);
    }
  }
  if (peeled != waits_for.size()) {
    return absl::InvalidArgumentError(
        "the rules contain a cycle: each request in it would have to "
        "complete before the next, so none can");
  }
  return schedule;
}

std::optional<std::uint64_t> RequestSchedule::Resolve(
    const RequestSelector &selector) const {
  if (!selector.by_kind) {
    if (selector.number < submitted_) return selector.number;
    return std::nullopt;
  }
  auto found = kind_indices_.find(selector);
  if (found == kind_indices_.end()) return std::nullopt;
  return found->second;
}

std::vector<RequestSchedule::Blocker> RequestSchedule::Blockers(
    std::uint64_t index) const {
  std::vector<Blocker> blockers;
  for (const RequestSelector &name : Names(index)) {
    auto rules = before_.find(name);
    if (rules == before_.end()) continue;
    for (const RequestSelector &first : rules->second) {
      std::optional<std::uint64_t> resolved = Resolve(first);
      if (resolved.has_value() && !completed_.contains(first)) {
        blockers.push_back({.selector = first.ToString(), .index = *resolved});
      }
    }
  }
  return blockers;
}

// A breadth-first walk from `index` over the requests it waits for that are
// themselves deferred; each is visited once, so it ends. `came_from` records
// how each was reached, to name the way back.
absl::Status RequestSchedule::CheckNoSelfWait(std::uint64_t index) const {
  absl::flat_hash_map<std::uint64_t, std::pair<std::uint64_t, std::string>>
      came_from;
  std::vector<std::uint64_t> queue = {index};
  for (std::size_t next = 0; next < queue.size(); ++next) {
    std::uint64_t at = queue[next];
    for (const Blocker &blocker : Blockers(at)) {
      if (blocker.index == index) {
        return SelfWait(index, at, came_from, blocker);
      }
      if (waiting_.contains(blocker.index) &&
          came_from.try_emplace(blocker.index, at, blocker.selector).second) {
        queue.push_back(blocker.index);
      }
    }
  }
  return absl::OkStatus();
}

absl::Status RequestSchedule::SelfWait(
    std::uint64_t index, std::uint64_t last,
    const absl::flat_hash_map<std::uint64_t,
                              std::pair<std::uint64_t, std::string>> &came_from,
    const Blocker &closing) const {
  std::vector<std::string> path = {closing.selector};
  for (std::uint64_t at = last; at != index; at = came_from.at(at).first) {
    path.push_back(came_from.at(at).second);
  }
  std::ranges::reverse(path);
  std::vector<std::string> names;
  for (const RequestSelector &name : Names(index)) {
    names.push_back(name.ToString());
  }
  return absl::FailedPreconditionError(
      absl::StrCat(absl::StrJoin(names, " = "), " waits for itself through ",
                   absl::StrJoin(path, ", ")));
}

std::uint64_t RequestSchedule::Submit(std::size_t disk, RequestKind kind) {
  std::uint64_t index = submitted_++;
  std::uint64_t ordinal = kind_counts_[{disk, kind}]++;
  RequestSelector selector = RequestSelector::OfKind(disk, kind, ordinal);
  if (named_.contains(selector)) {
    kind_names_.emplace(index, selector);
    kind_indices_.emplace(selector, index);
  }
  return index;
}

std::vector<RequestSelector> RequestSchedule::Names(std::uint64_t index) const {
  std::vector<RequestSelector> names = {RequestSelector::Global(index)};
  auto found = kind_names_.find(index);
  if (found != kind_names_.end()) names.push_back(found->second);
  return names;
}

bool RequestSchedule::Blocked(std::uint64_t index) const {
  return std::ranges::any_of(Names(index), [this](const RequestSelector &name) {
    auto found = before_.find(name);
    return found != before_.end() &&
           std::ranges::any_of(found->second,
                               [this](const RequestSelector &first) {
                                 return !completed_.contains(first);
                               });
  });
}

void RequestSchedule::Defer(std::uint64_t index,
                            absl::AnyInvocable<absl::Status()> release) {
  waiting_.emplace(index, std::move(release));
}

absl::Status RequestSchedule::Complete(std::uint64_t index) {
  for (const RequestSelector &name : Names(index)) {
    if (firsts_.contains(name)) completed_.insert(name);
  }
  std::vector<absl::AnyInvocable<absl::Status()>> released;
  for (auto it = waiting_.begin(); it != waiting_.end();) {
    if (Blocked(it->first)) {
      ++it;
      continue;
    }
    released.push_back(std::move(it->second));
    it = waiting_.erase(it);
  }
  for (absl::AnyInvocable<absl::Status()> &release : released) {
    RETURN_IF_ERROR(std::move(release)());
  }
  return absl::OkStatus();
}

bool RequestSchedule::Submitted(const RequestSelector &selector) const {
  if (!selector.by_kind) return selector.number < submitted_;
  auto found = kind_counts_.find({selector.disk, selector.kind});
  return found != kind_counts_.end() && selector.number < found->second;
}

std::vector<std::string> RequestSchedule::Unfinished() const {
  std::vector<std::string> lines;
  for (const auto &entry : waiting_) {
    for (const RequestSelector &name : Names(entry.first)) {
      std::vector<std::string> own = UnfinishedFor(name);
      lines.insert(lines.end(), own.begin(), own.end());
    }
  }
  return lines;
}

std::vector<std::string> RequestSchedule::UnfinishedFor(
    const RequestSelector &name) const {
  std::vector<std::string> lines;
  auto rules = before_.find(name);
  if (rules == before_.end()) return lines;
  for (const RequestSelector &first : rules->second) {
    if (completed_.contains(first)) continue;
    lines.push_back(absl::StrCat(
        name.ToString(), " waits for ", first.ToString(), ", which ",
        Submitted(first) ? "has not completed" : "was never submitted"));
  }
  return lines;
}

}  // namespace dcfs
