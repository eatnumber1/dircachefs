// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/text_checks.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "re2/re2.h"
#include "tools/refusal.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/repo_shape/markdown_text.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr size_t kMaxColumns = 80;
// A word this long, such as a URL, cannot be broken.
constexpr size_t kUnbreakableWord = 20;

constexpr Literal kApprovedBinaries = "tools/approved_binaries.txt";
constexpr Rule kMarkdownStyle("docs/rules/style/markdown-style.md");

// The characters of `line`, which is UTF-8: every byte but a continuation byte
// starts one.
size_t Columns(std::string_view line) {
  constexpr unsigned kTopBits = 0xC0;
  constexpr unsigned kContinuation = 0x80;
  return static_cast<size_t>(absl::c_count_if(line, [](char c) {
    return (static_cast<unsigned char>(c) & kTopBits) != kContinuation;
  }));
}

bool IsLongLine(std::string_view line) {
  size_t columns = Columns(line);
  if (columns <= kMaxColumns) return false;
  size_t longest = 0;
  for (std::string_view word :
       absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
    longest = std::max(longest, Columns(word));
  }
  return longest < kUnbreakableWord || columns - longest > kMaxColumns;
}

int CountLongLines(std::string_view text) {
  return static_cast<int>(absl::c_count_if(TextLines(text), IsLongLine));
}

int CountLongMarkdownLines(std::string_view text) {
  static const absl::NoDestructor<RE2> kLinkDefinition(R"(^\s*\[[^\]]+\]:\s)");
  return static_cast<int>(
      absl::c_count_if(MarkdownLines(text), [](const MarkdownLine &line) {
        return !line.fenced && !line.text.starts_with('|') &&
               IsLongLine(line.text) &&
               !RE2::PartialMatch(line.text, *kLinkDefinition);
      }));
}

// The file of the rule that holds the lines of `path` to 80 columns.
Rule LongLineRule(std::string_view path) {
  if (path.ends_with(".md")) return kMarkdownStyle;
  if (path.ends_with(".py")) return Rule("docs/rules/style/python-style.md");
  if (path.starts_with("test/qemu/guest/")) {
    return Rule("docs/rules/style/guest-scripts-busybox-sh.md");
  }
  if (path.ends_with(".sh")) {
    return Rule("docs/rules/style/host-scripts-bash.md");
  }
  return Rule("docs/rules/style/bazel-style.md");
}

// Whether the long lines and split spans of `path` are ours to mend. A rule
// file is read in the page that is made from it.
bool IsWrapped(std::string_view path) {
  static const absl::NoDestructor<RE2> kRuleFile(R"(^docs/rules/[^/]+/)");
  if (path.starts_with("third_party/") || RE2::PartialMatch(path, *kRuleFile)) {
    return false;
  }
  return path.ends_with(".md") || path.ends_with(".py") ||
         path.ends_with(".sh") || path.ends_with(".bzl") ||
         BaseName(path) == "BUILD.bazel" || BaseName(path) == ".bazelrc";
}

// The counts, by `count_in`, of the files that `is_read` says to read.
FileCounts CountsOf(const SourceTree &tree,
                    absl::FunctionRef<bool(std::string_view)> is_read,
                    absl::FunctionRef<int(std::string_view)> count_in) {
  FileCounts counts;
  for (const auto &[path, unused] : tree.files()) {
    if (!is_read(path)) continue;
    std::optional<std::string_view> text = tree.Text(path);
    if (!text.has_value()) continue;
    int count = count_in(*text);
    if (count > 0) counts[path] = count;
  }
  return counts;
}

// What a tool printed, which is not text of ours.
bool IsCapture(std::string_view path) {
  static const absl::NoDestructor<RE2> kCapture(
      R"(docs/plan/notes/(?:osv-scan-.*\.txt|.*/runs/.*)"
      R"(|f983-release-completed-charges/captures/f1103-)"
      R"((?:burst-probe\.tsv|usage-panel\.txt)))");
  return RE2::FullMatch(path, *kCapture);
}

}  // namespace

std::vector<Refusal> LongLines(const SourceTree &tree) {
  FileCounts counts = CountsOf(
      tree,
      [](std::string_view path) {
        return IsWrapped(path) && !path.ends_with(".md");
      },
      CountLongLines);
  counts.merge(CountsOf(
      tree,
      [](std::string_view path) {
        return IsWrapped(path) && path.ends_with(".md");
      },
      CountLongMarkdownLines));
  return CompareCounts(tree, counts,
                       {.list = "tools/repo_shape_long_lines.txt",
                        .what = "line(s) over 80 columns",
                        .fix = "wrap the long lines to 80 columns",
                        .rule = kMarkdownStyle},
                       LongLineRule);
}

std::vector<Refusal> SplitCodeSpans(const SourceTree &tree) {
  return CompareCounts(tree,
                       CountsOf(
                           tree,
                           [](std::string_view path) {
                             return IsWrapped(path) && path.ends_with(".md");
                           },
                           CountSplitCodeSpans),
                       {.list = "tools/repo_shape_split_spans.txt",
                        .what = "split code span(s)",
                        .fix = "join each code span onto one line",
                        .rule = kMarkdownStyle});
}

std::vector<Refusal> MarkdownForm(const SourceTree &tree) {
  absl::btree_set<std::string> exempt = UnmodifiedCopies(tree);
  return CompareCounts(
      tree,
      CountsOf(
          tree,
          [&exempt](std::string_view path) {
            return path.ends_with(".md") && !exempt.contains(path);
          },
          [](std::string_view text) {
            return IsGeneratedPage(text) ? 0 : CountMarkdownFormProblems(text);
          }),
      {.list = "tools/repo_shape_markdown_form.txt",
       .what = "Markdown form problem(s)",
       .fix = "use `-` for a bullet and name the language of each opening "
              "code fence (`text` for output)",
       .rule = kMarkdownStyle});
}

std::vector<Refusal> FirstPersonInDocs(const SourceTree &tree) {
  return CompareCounts(
      tree,
      CountsOf(
          tree,
          [](std::string_view path) {
            return absl::ConsumePrefix(&path, "docs/") &&
                   path.ends_with(".md") && !absl::StrContains(path, '/');
          },
          CountFirstPersonLines),
      {.list = "tools/repo_shape_first_person.txt",
       .what = "line(s) in the first person",
       .fix = "rewrite the sentence without I, we, our or us",
       .rule = Rule("docs/rules/style/no-first-person-in-reference-docs.md")});
}

std::vector<Refusal> AsciiOnly(const SourceTree &tree) {
  absl::btree_set<std::string> exempt = UnmodifiedCopies(tree);
  for (const std::vector<std::string> &row :
       TableRows(tree, kApprovedBinaries.view())) {
    exempt.insert(row.front());
  }
  FileCounts counts;
  for (const auto &[path, bytes] : tree.files()) {
    if (!bytes.has_value() || exempt.contains(path) || IsCapture(path) ||
        IsGeneratedPage(*bytes)) {
      continue;
    }
    int count = static_cast<int>(
        absl::c_count_if(TextLines(*bytes), [](std::string_view line) {
          return !absl::c_all_of(line, absl::ascii_isascii);
        }));
    if (count > 0) counts[path] = count;
  }
  return CompareCounts(
      tree, counts,
      {.list = "tools/repo_shape_non_ascii.txt",
       .what = "line(s) with a non-ASCII character",
       .fix = "replace each with ASCII (a comment's dash is ` -- `)",
       .rule = Rule("docs/rules/style/ascii-only.md")});
}

std::vector<Refusal> ApprovedBinaries(const SourceTree &tree) {
  constexpr Rule kNoBlobs("docs/rules/style/no-binary-blobs.md");
  constexpr size_t kFields = 3;
  std::vector<Refusal> refusals;
  absl::btree_set<std::string> listed;
  for (const std::vector<std::string> &row :
       TableRows(tree, kApprovedBinaries.view())) {
    const std::string &path = row.front();
    listed.insert(path);
    if (row.size() < kFields ||
        std::any_of(row.begin(), row.begin() + kFields,
                    [](const std::string &field) { return field.empty(); })) {
      refusals.emplace_back(
          Phrase::About(path, "has a row in ", kApprovedBinaries.view(),
                        " without three non-empty fields (path | approver and "
                        "date | reason)"),
          Phrase("write all three fields of its row"), kNoBlobs);
    }
    if (!tree.binaries().contains(path)) {
      refusals.emplace_back(
          Phrase::About(path, "is listed in ", kApprovedBinaries.view(),
                        " but is not a tracked binary file"),
          Phrase("remove its row"), kNoBlobs);
    }
  }
  for (const std::string &path : tree.binaries()) {
    if (listed.contains(path)) continue;
    refusals.emplace_back(
        Phrase::About(path,
                      "is a binary file (git: i/-text) and is not "
                      "listed in ",
                      kApprovedBinaries.view()),
        Phrase("remove it and add the artifact as a pinned Bazel external "
               "(sha256-checked), or ask russ to approve it and list it"),
        kNoBlobs);
  }
  return refusals;
}

std::vector<Refusal> AgentsMdLinks(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kScheme("^[a-z][a-z0-9+.-]*:");
  std::vector<Refusal> refusals;
  for (const MarkdownLink &link :
       MarkdownLinks(tree.Text("AGENTS.md").value_or(""))) {
    if (link.target.starts_with('#') ||
        RE2::PartialMatch(link.target, *kScheme)) {
      continue;
    }
    std::string_view path = link.target.substr(0, link.target.find('#'));
    absl::ConsumePrefix(&path, "/");
    if (tree.IsFile(path)) continue;
    refusals.emplace_back(
        Phrase::About(absl::StrCat("AGENTS.md:", link.line), "links ", path,
                      ", which does not exist"),
        Phrase("link the file's new path, or drop the link"),
        Rule("docs/rules/_agents.md"));
  }
  return refusals;
}

std::vector<Refusal> ThirdPartyReadmes(const SourceTree &tree) {
  absl::btree_set<std::string> directories;
  for (const auto &[path, unused] : tree.files()) {
    std::string_view rest = path;
    if (!absl::ConsumePrefix(&rest, "third_party/")) continue;
    size_t slash = rest.find('/');
    if (slash != std::string_view::npos) {
      directories.insert(absl::StrCat("third_party/", rest.substr(0, slash)));
    }
  }
  std::vector<Refusal> refusals;
  for (const std::string &directory : directories) {
    if (tree.IsFile(absl::StrCat(directory, "/README.md"))) continue;
    refusals.emplace_back(
        Phrase::About(absl::StrCat(directory, "/"),
                      "has no README.md (a pin's README says what it is and "
                      "how to update it)"),
        Phrase("add a README.md with a Pin section (version, URL, sha256, how "
               "obtained, date) and an 'Updating the pin' procedure"),
        Rule("docs/rules/style/third-party-by-bazel.md"));
  }
  return refusals;
}

}  // namespace dcfs
