// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_profile.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "simdjson.h"

namespace dcfs {
namespace {

constexpr size_t kLongestShown = 3;
constexpr double kMicrosecondsPerSecond = 1e6;

constexpr std::array<std::string_view, 7> kOurs = {
    "bedrock", "dcfs", "fusewire", "tools", "bench", "examples", "test"};
constexpr std::array<std::string_view, kProfileParts> kTitles = {
    "Repository fetches (not @dcfs_llvm)",
    "@dcfs_llvm fetch and extraction",
    "Third-party builds",
    "Our compile and link",
    "Other actions",
    "Test execution",
    "Critical path (Bazel's)",
};

struct Interval {
  int64_t start = 0;
  int64_t end = 0;
};

// The string `key` of `object`, empty if it has none.
std::string_view Text(simdjson::dom::element object, std::string_view key) {
  std::string_view text;
  if (object.at_key(key).get(text) != simdjson::SUCCESS) return "";
  return text;
}

// When a complete event ran. One without a duration took no time; one without
// a start is an error.
absl::StatusOr<Interval> TimeOf(simdjson::dom::element event) {
  int64_t start = 0;
  if (event.at_key("ts").get(start) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder()
           << "an event has no time: " << Text(event, "name");
  }
  int64_t duration = 0;
  simdjson::error_code error = event.at_key("dur").get(duration);
  if (error != simdjson::SUCCESS && error != simdjson::NO_SUCH_FIELD) {
    return InvalidArgumentErrorBuilder()
           << "an event has a duration that is no whole number: "
           << Text(event, "name");
  }
  return Interval{.start = start, .end = start + duration};
}

ProfilePart PartOfAction(simdjson::dom::element event) {
  std::string_view mnemonic;
  std::string_view target;
  simdjson::dom::element args;
  if (event.at_key("args").get(args) == simdjson::SUCCESS) {
    mnemonic = Text(args, "mnemonic");
    target = Text(args, "target");
  }
  if (mnemonic == "TestRunner") return ProfilePart::kTest;
  if (target.starts_with('@')) return ProfilePart::kThirdParty;
  if (absl::ConsumePrefix(&target, "//")) {
    std::string_view top = target.substr(0, target.find_first_of("/:"));
    if (top == "third_party") return ProfilePart::kThirdParty;
    return absl::c_contains(kOurs, top) ? ProfilePart::kOurs
                                        : ProfilePart::kOther;
  }
  std::string_view output = Text(event, "out");
  if (output.starts_with("external/") ||
      absl::StrContains(output, "/external/")) {
    return ProfilePart::kThirdParty;
  }
  return ProfilePart::kOther;
}

// The row that counts the complete event `event`, if one does.
std::optional<ProfilePart> PartOf(simdjson::dom::element event) {
  std::string_view category = Text(event, "cat");
  if (category == "Fetching repository") {
    // The canonical name, as @@bedrock++toolchain+llvm_release.
    std::string_view repository = Text(event, "name");
    size_t before = repository.find_last_of("@+");
    if (before != std::string_view::npos) repository.remove_prefix(before + 1);
    return repository == "llvm_release" ? ProfilePart::kLlvm
                                        : ProfilePart::kFetch;
  }
  if (category == "action processing") return PartOfAction(event);
  if (category == "critical path component") return ProfilePart::kCriticalPath;
  return std::nullopt;
}

// The row of the events that ran in `intervals`.
ProfileRow RowOf(std::vector<Interval> intervals) {
  absl::c_sort(intervals, [](const Interval &a, const Interval &b) {
    return a.start < b.start;
  });
  ProfileRow row = {.wall = 0, .busy = 0, .events = intervals.size()};
  std::optional<int64_t> covered;
  for (const Interval &interval : intervals) {
    row.busy += interval.end - interval.start;
    int64_t from = std::max(interval.start, covered.value_or(interval.start));
    int64_t to = std::max(interval.end, from);
    row.wall += to - from;
    covered = to;
  }
  return row;
}

// The times the total is made of.
struct Span {
  std::optional<int64_t> start;
  std::optional<int64_t> end;

  void Include(const Interval &interval) {
    start = std::min(start.value_or(interval.start), interval.start);
    end = std::max(end.value_or(interval.end), interval.end);
  }
};

std::string Seconds(int64_t microseconds) {
  return absl::StrFormat(
      "%.1f", static_cast<double>(microseconds) / kMicrosecondsPerSecond);
}

}  // namespace

absl::StatusOr<ProfileSummary> SummarizeProfile(std::string_view profile) {
  simdjson::dom::parser parser;
  simdjson::dom::array events;
  simdjson::error_code error = parser.parse(profile.data(), profile.size())
                                   .at_key("traceEvents")
                                   .get(events);
  if (error != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder()
           << "not a Bazel profile: " << simdjson::error_message(error);
  }
  ProfileSummary summary;
  std::array<std::vector<Interval>, kProfileParts> intervals;
  Span all;
  std::optional<int64_t> first_marker;
  std::optional<int64_t> complete;
  for (simdjson::dom::element event : events) {
    std::string_view name = Text(event, "name");
    if (Text(event, "cat") == "build phase marker") {
      ASSIGN_OR_RETURN(Interval marker, TimeOf(event));
      first_marker =
          std::min(first_marker.value_or(marker.start), marker.start);
      if (name == "Complete build") complete = marker.start;
    }
    // "X" is a complete event: one with a start and a duration.
    if (Text(event, "ph") != "X") continue;
    ASSIGN_OR_RETURN(Interval interval, TimeOf(event));
    all.Include(interval);
    std::optional<ProfilePart> part = PartOf(event);
    if (!part.has_value()) continue;
    intervals.at(static_cast<size_t>(*part)).push_back(interval);
    if (*part == ProfilePart::kCriticalPath) {
      summary.longest.push_back({.duration = interval.end - interval.start,
                                 .name = std::string(name)});
    }
  }
  int64_t start = first_marker.value_or(all.start.value_or(0));
  summary.total = complete.value_or(all.end.value_or(start)) - start;
  absl::c_transform(intervals, summary.rows.begin(), RowOf);
  // The components run one after the other.
  ProfileRow &critical =
      summary.rows.at(static_cast<size_t>(ProfilePart::kCriticalPath));
  critical.wall = critical.busy;
  absl::c_stable_sort(summary.longest,
                      [](const ProfileComponent &a, const ProfileComponent &b) {
                        return a.duration > b.duration;
                      });
  summary.longest.resize(std::min(summary.longest.size(), kLongestShown));
  return summary;
}

std::string ProfileTable(std::string_view name, const ProfileSummary &summary) {
  std::string table = absl::StrCat("#### ", name,
                                   "\n\n"
                                   "| What | Wall (s) | Busy (s) | n |\n"
                                   "|---|---:|---:|---:|\n"
                                   "| Total wall | ",
                                   Seconds(summary.total), " | | |\n");
  for (size_t i = 0; i < kProfileParts; ++i) {
    const ProfileRow &row = summary.rows.at(i);
    absl::StrAppend(&table, "| ", kTitles.at(i), " | ", Seconds(row.wall),
                    " | ", Seconds(row.busy), " | ", row.events, " |\n");
  }
  if (!summary.longest.empty()) {
    absl::StrAppend(&table, "\nLongest critical path components:\n");
  }
  for (const ProfileComponent &component : summary.longest) {
    absl::StrAppend(&table, "- ", Seconds(component.duration),
                    " s: ", component.name, "\n");
  }
  absl::StrAppend(
      &table,
      "\nWall is the time at least one such event was running (rows "
      "overlap); busy is the sum of the events' durations.\n");
  return table;
}

}  // namespace dcfs
