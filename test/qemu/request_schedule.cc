// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/request_schedule.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"

namespace dcfs {
namespace {

constexpr std::size_t kRuleWords = 4;
constexpr std::size_t kFirstAt = 1;
constexpr std::size_t kLastAt = 3;

struct Rule {
  std::uint64_t first;
  std::uint64_t last;
};

absl::StatusOr<Rule> ParseRule(std::string_view line) {
  std::vector<std::string_view> words =
      absl::StrSplit(line, ' ', absl::SkipWhitespace());
  Rule rule = {.first = 0, .last = 0};
  if (words.size() != kRuleWords || words[0] != "order" ||
      words[2] != "before" || !absl::SimpleAtoi(words[kFirstAt], &rule.first) ||
      !absl::SimpleAtoi(words[kLastAt], &rule.last)) {
    return absl::InvalidArgumentError(
        absl::StrCat("'", line,
                     "' is not a rule of the form `order N before "
                     "M` (N and M are request numbers)"));
  }
  if (rule.first == rule.last) {
    return absl::InvalidArgumentError(
        absl::StrCat("request ", rule.first, " cannot complete before itself"));
  }
  return rule;
}

}  // namespace

absl::StatusOr<RequestSchedule> RequestSchedule::Parse(std::string_view text) {
  RequestSchedule schedule;
  // The rules not yet shown to be free of a cycle: how many requests each
  // still waits for, and which wait for it.
  absl::flat_hash_map<std::uint64_t, int> waits_for;
  absl::flat_hash_map<std::uint64_t, std::vector<std::uint64_t>> followers;
  for (std::string_view line : absl::StrSplit(text, absl::ByAnyChar("\n;"))) {
    line = line.substr(0, line.find('#'));
    if (absl::StripAsciiWhitespace(line).empty()) continue;
    ASSIGN_OR_RETURN(Rule rule, ParseRule(line));
    schedule.before_[rule.last].push_back(rule.first);
    schedule.firsts_.insert(rule.first);
    ++waits_for[rule.last];
    waits_for.try_emplace(rule.first, 0);
    followers[rule.first].push_back(rule.last);
  }
  // Peel the requests that wait for nothing; what is left is a cycle.
  std::vector<std::uint64_t> free;
  for (const auto &[request, count] : waits_for) {
    if (count == 0) free.push_back(request);
  }
  std::size_t peeled = 0;
  while (!free.empty()) {
    std::uint64_t request = free.back();
    free.pop_back();
    ++peeled;
    for (std::uint64_t follower : followers[request]) {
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

bool RequestSchedule::Blocked(std::uint64_t index) const {
  auto found = before_.find(index);
  if (found == before_.end()) return false;
  return std::ranges::any_of(found->second, [this](std::uint64_t first) {
    return !completed_.contains(first);
  });
}

void RequestSchedule::Defer(std::uint64_t index,
                            absl::AnyInvocable<absl::Status()> release) {
  waiting_.emplace(index, std::move(release));
}

absl::Status RequestSchedule::Complete(std::uint64_t index) {
  if (firsts_.contains(index)) completed_.insert(index);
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

std::vector<std::string> RequestSchedule::Unfinished() const {
  std::vector<std::string> lines;
  for (const auto &entry : waiting_) {
    for (std::uint64_t first : before_.at(entry.first)) {
      if (completed_.contains(first)) continue;
      lines.push_back(absl::StrCat(
          "request ", entry.first, " waits for request ", first, ", which ",
          first >= submitted_ ? "was never submitted" : "has not completed"));
    }
  }
  return lines;
}

}  // namespace dcfs
