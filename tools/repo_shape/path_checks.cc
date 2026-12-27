// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/path_checks.h"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "groundrules/refusal.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/path_calls.h"
#include "tools/repo_shape/settings_read.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr Rule kFdsRule("docs/rules/design/fds-never-paths.md");

// The files that define the wrappers.
bool DefinesWrappers(std::string_view path) {
  static constexpr std::array<std::string_view, 4> kFiles = {
      "bedrock/backing_syscalls.cc", "bedrock/syscalls.cc",
      "bedrock/syscalls_process.cc", "dcfs/syscalls_flock.cc"};
  return absl::c_contains(kFiles, path);
}

// A source and a function in it.
using Place = std::pair<std::string, std::string>;

// Reads the wrappers of `header`, and refuses one that has none: the check
// would pass every call.
PathWrappers ReadWrappers(const SourceTree &tree, std::string_view header,
                          std::vector<Refusal> &refusals) {
  PathWrappers wrappers = PathWrappersOf(tree.Text(header).value_or(""));
  if (wrappers.path_only.empty() && wrappers.at.empty()) {
    refusals.emplace_back(
        Phrase::About(header,
                      "declares no wrapper that takes a path, so the check "
                      "would pass every call"),
        Phrase("name the path parameters of its wrappers `path` or "
               "`pathname`, or teach PathWrappersOf the new name"),
        kFdsRule);
  }
  return wrappers;
}

// The place of a `finding` row, or an empty one for a row of another form.
Place PlaceOfFinding(const std::vector<std::string> &row) {
  constexpr size_t kFields = 4;
  if (row.size() != kFields || row.back().empty()) return {};
  if (row[2] != "owner: Product" && row[2] != "owner: Mechanization") return {};
  size_t colon = row[1].find(':');
  if (colon == std::string::npos) return {};
  return {row[1].substr(0, colon), row[1].substr(colon + 1)};
}

// The place of a row that gives a reason, or an empty one for a row of another
// form.
Place PlaceOfReason(const std::vector<std::string> &row) {
  constexpr size_t kFields = 3;
  if (row.size() < kFields || row[2].empty()) return {};
  return {row[0], row[1]};
}

// The places that the list names, by how many rows each has.
absl::btree_map<Place, int> ListedPlaces(const SourceTree &tree,
                                         std::vector<Refusal> &refusals) {
  absl::btree_map<Place, int> places;
  for (const std::vector<std::string> &row : TableRows(tree, kPathsList)) {
    bool is_finding = row[0] == "finding";
    Place place = is_finding ? PlaceOfFinding(row) : PlaceOfReason(row);
    if (!place.first.empty() && !place.second.empty()) {
      ++places[place];
      continue;
    }
    refusals.emplace_back(
        Phrase::About(kPathsList, "has the row `", absl::StrJoin(row, " | "),
                      "`, not of the form `",
                      is_finding ? "finding | PATH:FUNCTION | owner: "
                                   "Product|Mechanization | ruling"
                                 : "path | function | reason",
                      "` with no field empty"),
        Phrase("write the row in that form"), kFdsRule);
  }
  return places;
}

}  // namespace

std::vector<Refusal> FdsNeverPaths(const SourceTree &tree,
                                   const SourceTree &shipped) {
  std::vector<Refusal> refusals;
  PathWrappers syscalls = ReadWrappers(tree, kSyscallsHeader, refusals);
  PathWrappers backing = ReadWrappers(tree, kBackingHeader, refusals);
  absl::btree_map<Place, int> listed = ListedPlaces(tree, refusals);
  absl::btree_map<Place, int> unused = listed;
  for (const SourceFile &source : FilesOf(shipped, [](std::string_view path) {
         return IsCxxFile(path) && IsBelowOneOf(path, kProductTops) &&
                !DefinesWrappers(path);
       })) {
    for (const PathCall &call : PathCallsOf(source, syscalls, backing)) {
      Place place(source.path, call.function);
      unused.erase(place);
      if (listed.contains(place)) continue;
      refusals.emplace_back(
          Phrase::About(
              absl::StrCat(source.path, ":", call.line, ": ", call.function),
              "calls ", call.call,
              ", which resolves a path from the current directory or from / "
              "(after startup the daemon reaches objects through descriptors "
              "and handles, never paths)"),
          Phrase("reach the object through a held descriptor (an *at call on a "
                 "directory fd, open_by_handle_at, /proc/self/fd/N of a held "
                 "fd); a call that runs only at startup or in a helper process "
                 "gets a row `",
                 source.path, " | ", call.function, " | reason` in ",
                 kPathsList),
          kFdsRule);
    }
  }
  for (const auto &[place, rows] : listed) {
    if (rows > 1) {
      refusals.emplace_back(
          Phrase::About(kPathsList, "lists ", place.first, " | ", place.second,
                        " ", rows, " times"),
          Phrase("keep one row for it"), kFdsRule);
    }
  }
  for (const auto &[place, unused_rows] : unused) {
    refusals.emplace_back(
        Phrase::About(kPathsList, "lists ", place.first, " | ", place.second,
                      ", which calls no wrapper that resolves a path (the "
                      "list only shrinks)"),
        Phrase("remove the row"), kFdsRule);
  }
  return refusals;
}

}  // namespace dcfs
