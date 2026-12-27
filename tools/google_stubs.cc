// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/google_stubs.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "tools/pinned_guides.h"
#include "tools/rules_gen.h"

namespace dcfs {
namespace {

// A row of the table without its section.
struct Row {
  std::vector<std::string> audience;
  std::string strength = "rule";
  std::vector<std::string> checks;
};

// Reads a line of the table into `rows`. Returns what is wrong with it, or
// nothing.
std::optional<std::string> ReadRow(std::string_view line,
                                   absl::btree_map<std::string, Row> &rows) {
  constexpr size_t kFields = 3;  // and the checks
  std::vector<std::string> fields = absl::StrSplit(line, '\t');
  if (fields.size() != kFields && fields.size() != kFields + 1) {
    return "is not source, audience and strength separated by tabs, then "
           "optionally checks";
  }
  Row row = {.audience = absl::StrSplit(fields[1], ',', absl::SkipEmpty()),
             .strength = fields[2],
             .checks = {}};
  if (fields.size() > kFields) {
    row.checks = absl::StrSplit(fields[kFields], ',');
    if (absl::c_linear_search(row.checks, "")) {
      return absl::StrCat("mechanized checks ", fields[kFields],
                          " has an empty name; name the checks that enforce "
                          "the whole section, or drop the field");
    }
  }
  if (row.audience.empty()) return "audience is empty";
  for (const std::string &one : row.audience) {
    if (!absl::c_linear_search(kAudiences, one)) {
      return absl::StrCat("audience ", one, " is not one of ",
                          absl::StrJoin(kAudiences, ", "));
    }
  }
  if (!absl::c_linear_search(kStrengths, row.strength)) {
    return absl::StrCat("strength ", row.strength, " is not one of ",
                        absl::StrJoin(kStrengths, ", "));
  }
  if (!rows.try_emplace(fields[0], std::move(row)).second) {
    return absl::StrCat(fields[0], " is listed twice");
  }
  return std::nullopt;
}

absl::btree_map<std::string, Row> ReadTable(
    std::string_view table, std::vector<std::string> &problems) {
  absl::btree_map<std::string, Row> rows;
  int number = 0;
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    ++number;
    if (absl::StripAsciiWhitespace(line).empty() || line.starts_with('#')) {
      continue;
    }
    std::optional<std::string> problem = ReadRow(line, rows);
    if (problem.has_value()) {
      problems.push_back(
          absl::StrCat(kStubTable, ": line ", number, ": ", *problem));
    }
  }
  return rows;
}

// The stub's file name without its ending. In the Markdown guides it is made
// from the title, since upstream gives a heading another section's anchor
// (3.16.5 of the Python guide has `s3.17-main`). The titles of the C++ guide
// repeat, but not its anchors.
std::string StubName(const PinnedGuide &guide, const GuideSection &section) {
  std::string name(guide.key);
  bool gap = true;
  for (char c : guide.html ? section.anchor : section.title) {
    if (!absl::ascii_isalnum(static_cast<unsigned char>(c))) {
      gap = true;
      continue;
    }
    if (gap) name.push_back('-');
    gap = false;
    name.push_back(absl::ascii_tolower(static_cast<unsigned char>(c)));
  }
  return name;
}

// The value of `mechanized` in a rule file.
std::string ChecksValue(const std::vector<std::string> &checks) {
  if (checks.empty()) return "none";
  if (checks.size() == 1) return checks.front();
  return absl::StrCat("[", absl::StrJoin(checks, ", "), "]");
}

std::string StubText(const PinnedGuide &guide, const GuideSection &section,
                     int order, const Row &row) {
  std::string source = absl::StrCat(guide.key, "#", section.anchor);
  return absl::StrCat(
      "---\nid: rule-", StubName(guide, section),
      "\nkind: law\nsource: ", source,
      "\nmechanized: ", ChecksValue(row.checks), "\naudience: [",
      absl::StrJoin(row.audience, ", "), "]\nstrength: ", row.strength,
      "\nsection: ", guide.key, "\norder: ", order, "\ntitle: ", section.title,
      "\n---\n\n",
      WrapText(absl::StrCat(guide.title, ", [", EscapeBrackets(section.title),
                            "][guide].")),
      "\n\n[guide]: ", guide.page, "#", section.anchor,
      "\n\nRead the pinned copy with:\n\n```bash\n"
      "tools/bazel run //tools:google_section -- ",
      source, "\n```\n");
}

}  // namespace

GoogleStubs MakeGoogleStubs(const FileTexts &guides, std::string_view table) {
  GoogleStubs made;
  absl::btree_map<std::string, Row> rows = ReadTable(table, made.problems);
  absl::btree_map<std::string, std::string> owners;
  absl::btree_set<std::string> sources;
  for (const PinnedGuide &guide : kPinnedGuides) {
    auto text = guides.find(guide.file);
    if (text == guides.end()) {
      made.problems.push_back(absl::StrCat(guide.file, ": is missing"));
      continue;
    }
    int order = 0;
    for (const GuideSection &section : GuideSections(guide, text->second)) {
      ++order;
      std::string source = absl::StrCat(guide.key, "#", section.anchor);
      sources.insert(source);
      std::string path =
          absl::StrCat(kStubDirectory, "/", StubName(guide, section), ".md");
      auto [owner, added] = owners.try_emplace(path, source);
      if (!added) {
        made.problems.push_back(
            absl::StrCat(path, ": is the file of ", owner->second, " and ",
                         source, "; rename one in tools/google_stubs.cc"));
        continue;
      }
      auto row = rows.find(source);
      made.stubs[path] = StubText(guide, section, order,
                                  row == rows.end() ? Row() : row->second);
    }
  }
  for (const auto &[source, row] : rows) {
    if (sources.contains(source)) continue;
    made.problems.push_back(
        absl::StrCat(kStubTable, ": names ", source,
                     ", which is not a section of the pinned copy; delete the "
                     "row"));
  }
  return made;
}

std::vector<StalePage> StaleGoogleStubs(const FileTexts &stubs,
                                        const FileTexts &files) {
  std::vector<StalePage> stale;
  for (const auto &[path, text] : stubs) {
    auto found = files.find(path);
    if (found == files.end()) {
      stale.push_back({.path = path, .reason = "is missing"});
    } else if (found->second != text) {
      stale.push_back({.path = path, .reason = "is stale"});
    }
  }
  std::string directory = absl::StrCat(kStubDirectory, "/");
  for (const auto &[path, text] : files) {
    if (!path.starts_with(directory) || stubs.contains(path) ||
        path.starts_with(absl::StrCat(directory, "_"))) {
      continue;
    }
    stale.push_back({.path = path,
                     .reason = "is for no section of the pinned copy",
                     .orphan = true});
  }
  return stale;
}

}  // namespace dcfs
