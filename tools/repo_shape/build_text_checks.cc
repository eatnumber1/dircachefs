// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/build_text_checks.h"

#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "re2/re2.h"
#include "tools/refusal.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr std::string_view kSuppressions = "tools/warning_suppressions.txt";
constexpr Rule kSuppressionRule("docs/rules/style/suppress-narrowly.md");
constexpr std::string_view kScanGroup = "all_cxx_sources";

// The text from the first `begin` to the first `end` behind it, or empty.
std::string_view Between(std::string_view text, std::string_view begin,
                         std::string_view end) {
  size_t at = text.find(begin);
  if (at == std::string_view::npos) return "";
  text.remove_prefix(at);
  return text.substr(0, text.find(end));
}

// The groups that //tools:approved_macros_test reads, as its BUILD file writes
// them.
std::string_view ScannedGroups(const SourceTree &tree) {
  return Between(tree.Text("tools/BUILD.bazel").value_or(""),
                 "_CXX_SOURCES = [", "\n]");
}

std::string BuildFileOf(std::string_view package) {
  return package.empty() ? "BUILD.bazel"
                         : absl::StrCat(package, "/BUILD.bazel");
}

// The directory of the nearest BUILD.bazel at `path` or above it, which is
// empty for the root.
std::optional<std::string_view> PackageOf(const SourceTree &tree,
                                          std::string_view path) {
  while (!path.empty()) {
    size_t slash = path.rfind('/');
    path = path.substr(0, slash == std::string_view::npos ? 0 : slash);
    if (tree.IsFile(BuildFileOf(path))) return path;
  }
  return std::nullopt;
}

// Why the scan does not read `path`, a file of `package`, or empty.
std::string WhyNotScanned(const SourceTree &tree, std::string_view path,
                          std::string_view package,
                          std::string_view scanned_groups) {
  std::string build(tree.Text(BuildFileOf(package)).value_or(""));
  std::string_view group =
      Between(build, absl::StrCat("name = \"", kScanGroup, "\""), "\n)");
  std::string label = absl::StrCat("//", package, ":", kScanGroup);
  std::string pattern = absl::StrCat("*", path.substr(path.rfind('.')));
  if (group.empty()) {
    return absl::StrCat("its package defines no ", kScanGroup, " group");
  }
  bool is_nested = path.rfind('/') != package.size();
  if (is_nested && !absl::StrContains(group, "**")) {
    return absl::StrCat("the glob of ", label,
                        " has no ** for its subdirectory");
  }
  if (!absl::StrContains(group, pattern)) {
    return absl::StrCat("the glob of ", label, " has no ", pattern);
  }
  std::string_view written = label;
  if (package == "tools") written.remove_prefix(written.find(':'));
  if (!absl::StrContains(scanned_groups, absl::StrCat("\"", written, "\""))) {
    return absl::StrCat("//tools:approved_macros_test does not read ", label);
  }
  return "";
}

bool IsBuildFile(std::string_view path) {
  std::string_view name = BaseName(path);
  return name.starts_with("BUILD") || name == ".bazelrc" ||
         path.ends_with(".bzl");
}

// The suppressions on `line` of a build file.
std::vector<std::string> SuppressedFlags(std::string_view line) {
  // The repository of a module, `name+/`, or one of an http_archive, `+name/`.
  static const absl::NoDestructor<RE2> kOfOthers(
      R"(--per_file_copt=(?:[\w-]+\[\+\]|\[\+\][\w-]+)/@)");
  static const absl::NoDestructor<RE2> kFlag(
      R"((?:^|[^\w-])(-w)(?:[^\w-]|$)|(-Wno-[\w+-]+))");
  std::vector<std::string> flags;
  line = line.substr(0, line.find(" #"));
  if (absl::StripLeadingAsciiWhitespace(line).starts_with('#') ||
      RE2::PartialMatch(line, *kOfOthers)) {
    return flags;
  }
  std::string_view all;
  std::string_view one;
  while (RE2::FindAndConsume(&line, *kFlag, &all, &one)) {
    flags.emplace_back(all.empty() ? one : all);
  }
  return flags;
}

// `#pragma` or _Pragma of a diagnostic, or one that makes the file a system
// header.
bool IsSuppressingPragma(std::string_view line) {
  static const absl::NoDestructor<RE2> kPragma(
      R"re(^\s*#\s*pragma\s+(?:clang|GCC)\s+(?:diagnostic|system_header)\b)re"
      R"re(|^[^"]*\b_Pragma\s*\(\s*"(?:clang|GCC)\s+)re"
      R"re((?:diagnostic|system_header)\b)re");
  line = absl::StripAsciiWhitespace(line);
  return !line.starts_with("//") && RE2::PartialMatch(line, *kPragma);
}

std::vector<std::string> SuppressionsOn(std::string_view path,
                                        std::string_view line) {
  if (IsBuildFile(path)) return SuppressedFlags(line);
  if (!IsSuppressingPragma(line)) return {};
  return {std::string(absl::StripAsciiWhitespace(line))};
}

// A row of tools/warning_suppressions.txt.
struct ApprovedSuppression {
  std::string path;
  std::string what;   // the flag, or the whole pragma
  std::string scope;  // what it is a suppression for
  bool used = false;
};

std::vector<ApprovedSuppression> ReadSuppressions(
    const SourceTree &tree, std::vector<Refusal> &refusals) {
  constexpr size_t kFields = 4;
  std::vector<ApprovedSuppression> approved;
  for (const std::vector<std::string> &row : TableRows(tree, kSuppressions)) {
    if (row.size() != kFields || absl::c_linear_search(row, "")) {
      refusals.emplace_back(
          Phrase::About(kSuppressions,
                        "has a row without its four fields: ", row[0]),
          Phrase("write the row as `path | flag or pragma | scope | reason`"),
          kSuppressionRule);
      continue;
    }
    approved.push_back({.path = row[0], .what = row[1], .scope = row[2]});
  }
  return approved;
}

// Whether each of `found`, the suppressions on one line of `path`, has a row
// that no other has used. It uses them.
bool AreApproved(std::vector<ApprovedSuppression> &approved,
                 std::string_view path, const std::vector<std::string> &found) {
  bool all = true;
  for (const std::string &what : found) {
    auto row = absl::c_find_if(
        approved, [path, &what](const ApprovedSuppression &candidate) {
          return !candidate.used && candidate.path == path &&
                 candidate.what == what;
        });
    if (row == approved.end()) {
      all = false;
    } else {
      row->used = true;
    }
  }
  return all;
}

// The rows of `approved` that no line has used.
std::vector<Refusal> UnusedRows(
    const std::vector<ApprovedSuppression> &approved) {
  std::vector<Refusal> refusals;
  for (const ApprovedSuppression &row : approved) {
    if (row.used) continue;
    refusals.emplace_back(
        Phrase::About(kSuppressions, "has `", row.what, "` (", row.scope,
                      ") for ", row.path, ", where no line has it"),
        Phrase("delete the row"), kSuppressionRule);
  }
  return refusals;
}

}  // namespace

std::vector<Refusal> NoAlpineLabels(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kAlpine(
      R"re(@alpine_|"alpine_|//third_party/alpine\b|\balpine_package\b)re"
      R"re(|alpinelinux\.org)re");
  std::vector<Refusal> refusals;
  for (const SourceFile &file : FilesOf(tree, [](std::string_view path) {
         return path == "MODULE.bazel" || path.ends_with(".bzl") ||
                BaseName(path) == "BUILD.bazel";
       })) {
    int number = 0;
    for (std::string_view line : TextLines(file.text)) {
      ++number;
      if (!RE2::PartialMatch(line, *kAlpine)) continue;
      refusals.emplace_back(
          Phrase::About(absl::StrCat(file.path, ":", number),
                        "names an Alpine repository or package"),
          Phrase("use the Debian tool (//test/env, //third_party/debian) or "
                 "our own kernel"),
          Rule("docs/plan/notes/F1338-guest-distro/plan-2026-12-15.md"));
    }
  }
  return refusals;
}

std::vector<Refusal> ScanCoversCxx(const SourceTree &tree) {
  static constexpr std::array<std::string_view, 7> kScanned = {
      "bedrock/",  "bench/",     "dcfs/", "examples/",
      "fusewire/", "test/qemu/", "tools/"};
  std::string_view scanned_groups = ScannedGroups(tree);
  std::vector<Refusal> refusals;
  for (const auto &[path, unused] : tree.files()) {
    if (!IsCxxFile(path) || !IsBelowOneOf(path, kScanned) ||
        absl::StrContains(path, "/style_matchers/")) {
      continue;
    }
    std::optional<std::string_view> package = PackageOf(tree, path);
    if (!package.has_value()) continue;
    std::string why = WhyNotScanned(tree, path, *package, scanned_groups);
    if (why.empty()) continue;
    refusals.emplace_back(
        Phrase::About(path,
                      "is not in the macro scan of "
                      "//tools:approved_macros_test: ",
                      why),
        Phrase("give the package's all_cxx_sources group a glob that reaches "
               "the file, and have //tools:approved_macros_test read the "
               "group"),
        Rule("docs/rules/style/macros-discouraged.md"));
  }
  return refusals;
}

std::vector<Refusal> WarningSuppressions(const SourceTree &tree) {
  std::vector<Refusal> refusals;
  std::vector<ApprovedSuppression> approved = ReadSuppressions(tree, refusals);
  absl::btree_set<std::string> exempt = UnmodifiedCopies(tree);
  for (const SourceFile &file : FilesOf(tree, [&exempt](std::string_view path) {
         if (exempt.contains(path)) return false;
         if (IsBuildFile(path)) return !path.starts_with("third_party/");
         return IsCxxFile(path) || path.ends_with(".c");
       })) {
    int number = 0;
    for (std::string_view line : TextLines(file.text)) {
      ++number;
      if (AreApproved(approved, file.path, SuppressionsOn(file.path, line))) {
        continue;
      }
      refusals.emplace_back(
          Phrase::About(absl::StrCat(file.path, ":", number),
                        "suppresses a warning in code of ours"),
          Phrase("fix the warning; if it cannot be fixed, add a row with the "
                 "scope and the reason to ",
                 kSuppressions,
                 ", at the narrowest scope (one target, one file, a few "
                 "lines)"),
          kSuppressionRule);
    }
  }
  absl::c_move(UnusedRows(approved), std::back_inserter(refusals));
  return refusals;
}

}  // namespace dcfs
