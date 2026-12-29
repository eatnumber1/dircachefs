// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/citation_checks.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/kernel_pins.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/citations.h"
#include "tools/repo_shape/comment_text.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr std::string_view kPinsList = "tools/repo_shape_kernel_pins.txt";
constexpr Rule kKernelRule("docs/rules/style/kernel-citation-form.md");
constexpr Rule kPinsRule("docs/rules/style/kernel-fact-pins.md");

// Our files with prose, but for the pages that are generated.
std::vector<SourceFile> FilesWithProse(const SourceTree &tree) {
  absl::btree_set<std::string> exempt = UnmodifiedCopies(tree);
  std::vector<SourceFile> files =
      FilesOf(tree, [&exempt](std::string_view path) {
        return (HasKnownComments(path) || path.ends_with(".md") ||
                path.ends_with(".tla")) &&
               !exempt.contains(path);
      });
  std::erase_if(
      files, [](const SourceFile &file) { return IsGeneratedPage(file.text); });
  return files;
}

// Whether `path` is a review or a report, which describes one commit.
bool IsReport(std::string_view path) {
  static const absl::NoDestructor<RE2> kReport(
      R"(docs/plan/(?:review-fixes\.md|audits/.*)"
      R"(|notes/(?:.*/runs/.*|.*(?:report|audit).*)))");
  return RE2::FullMatch(path, *kReport);
}

int CountKernelCitations(const SourceFile &file) {
  // A note directly in docs/plan/notes/ that is named for reviews is about
  // them.
  static const absl::NoDestructor<RE2> kReview(
      "docs/plan/notes/.*/.*review-.*");
  KernelLines lines = IsReport(file.path) || RE2::FullMatch(file.path, *kReview)
                          ? KernelLines::kAllowed
                          : KernelLines::kRefused;
  absl::btree_map<int, std::string> prose = ReadProse(file.path, file.text);
  int count = 0;
  for (const auto &[number, line] : prose) {
    auto next = prose.find(number + 1);
    if (HasBadKernelCitation(line, next == prose.end() ? "" : next->second,
                             lines)) {
      ++count;
    }
  }
  return count;
}

// A comment of a source that cites the kernel.
struct KernelComment {
  std::string path;
  int line = 0;
  std::string text;
  absl::btree_set<std::string> facts;
};

std::string PlaceOf(const KernelComment &comment) {
  return absl::StrCat(comment.path, ":", comment.line);
}

// The lines of `file` that are a comment and nothing else.
absl::btree_map<int, std::string> LinesOfComment(const SourceFile &file) {
  absl::btree_map<int, std::string> lines;
  if (file.path.ends_with(".sql")) {
    int number = 0;
    for (std::string_view line : TextLines(file.text)) {
      ++number;
      line = absl::StripAsciiWhitespace(line);
      if (line.starts_with("--")) lines[number] = line;
    }
    return lines;
  }
  for (const auto &[number, line] : ReadComments(file.path, file.text)) {
    if (line.alone) lines[number] = line.text;
  }
  return lines;
}

std::vector<KernelComment> KernelComments(const SourceTree &tree) {
  absl::btree_set<std::string> exempt = UnmodifiedCopies(tree);
  std::vector<KernelComment> comments;
  for (const SourceFile &file : FilesOf(tree, [&exempt](std::string_view path) {
         return IsProductSource(path) && !exempt.contains(path);
       })) {
    size_t first_of_file = comments.size();
    int previous = 0;
    for (const auto &[number, line] : LinesOfComment(file)) {
      if (comments.size() == first_of_file || number != previous + 1) {
        comments.push_back({.path = file.path, .line = number});
      }
      absl::StrAppend(&comments.back().text, line, "\n");
      previous = number;
    }
  }
  for (KernelComment &comment : comments) {
    comment.facts = KernelFactsCited(comment.text);
  }
  std::erase_if(comments, [](const KernelComment &comment) {
    return comment.facts.empty();
  });
  return comments;
}

enum class PinForm { kNone, kGood, kBadPinned, kEmptyRead };

PinForm FormOf(std::string_view comment) {
  static const absl::NoDestructor<RE2> kPinned(R"(\bPinned:)");
  // A block comment without stars, whose next line goes on with the names.
  static const absl::NoDestructor<RE2> kNamesRunOn(
      R"(\bPinned:(?:[,\s]*[A-Za-z_]\w*\.\w+)+[ \t]*\n\s*[A-Za-z_]\w*\.\w)");
  static const absl::NoDestructor<RE2> kRead(R"((?s)\bRead, not pinned:(.*))");
  static const absl::NoDestructor<RE2> kLeader(R"((?m)^\s*(?://+|--|/?\*+/?))");
  if (RE2::PartialMatch(comment, *kPinned)) {
    std::vector<PinnedCase> cases = PinnedCasesOf("", comment);
    bool good = !RE2::PartialMatch(comment, *kNamesRunOn) &&
                absl::c_all_of(cases, [](const PinnedCase &pin) {
                  return !pin.name.empty();
                });
    return good ? PinForm::kGood : PinForm::kBadPinned;
  }
  std::string reason;
  if (!RE2::PartialMatch(comment, *kRead, &reason)) return PinForm::kNone;
  RE2::GlobalReplace(&reason, *kLeader, " ");
  return absl::StripAsciiWhitespace(reason).empty() ? PinForm::kEmptyRead
                                                    : PinForm::kGood;
}

// A row of the list: how many comments of `path` that cite `facts` have no
// form.
struct KnownComments {
  std::string path;
  absl::btree_set<std::string> facts;
  int count = 0;
};

// The rows of `file|facts|class|count`.
std::vector<KnownComments> ReadKnownComments(const SourceTree &tree,
                                             std::vector<Refusal> &refusals) {
  constexpr size_t kFields = 4;
  std::vector<KnownComments> known;
  for (const std::vector<std::string> &row : TableRows(tree, kPinsList)) {
    int count = 0;
    if (row.size() != kFields || !absl::SimpleAtoi(row.back(), &count)) {
      refusals.emplace_back(
          Phrase::About(kPinsList,
                        "has a line that is no row: ", absl::StrJoin(row, "|")),
          Phrase("write the line as `file|facts|class|count`"), kPinsRule);
      continue;
    }
    known.push_back({.path = row[0],
                     .facts = absl::StrSplit(row[1], ' ', absl::SkipEmpty()),
                     .count = count});
  }
  return known;
}

// Takes one off the first row that `holds` says is of a comment.
bool TakeOne(std::vector<KnownComments> &known,
             absl::FunctionRef<bool(const KnownComments &)> holds) {
  auto row = absl::c_find_if(known, [&holds](const KnownComments &candidate) {
    return candidate.count > 0 && holds(candidate);
  });
  if (row == known.end()) return false;
  --row->count;
  return true;
}

// Takes the comments off the rows that count them and returns those that no row
// counts. The rows of the same facts go first, so that a comment with fewer
// does not take the row of one that has them all. After that, a row will do
// that has all the facts of the comment and more, of the same file if there is
// one: neither a trimmed citation nor a moved comment is new.
std::vector<KernelComment> NotCounted(std::vector<KernelComment> comments,
                                      std::vector<KnownComments> &known) {
  std::erase_if(comments, [&known](const KernelComment &comment) {
    return TakeOne(known, [&comment](const KnownComments &row) {
      return row.path == comment.path && row.facts == comment.facts;
    });
  });
  std::erase_if(comments, [&known](const KernelComment &comment) {
    auto has_facts = [&comment](const KnownComments &row) {
      return absl::c_includes(row.facts, comment.facts);
    };
    return TakeOne(known,
                   [&comment, &has_facts](const KnownComments &row) {
                     return row.path == comment.path && has_facts(row);
                   }) ||
           TakeOne(known, has_facts);
  });
  return comments;
}

// Every tail of each path from a `/` on, and the path: how a text names a file.
absl::flat_hash_set<std::string_view> TailsOfPaths(const SourceTree &tree) {
  absl::flat_hash_set<std::string_view> tails;
  for (const auto &[path, unused] : tree.files()) {
    std::string_view tail = path;
    tails.insert(tail);
    for (size_t slash = tail.find('/'); slash != std::string_view::npos;
         slash = tail.find('/')) {
      tail.remove_prefix(slash + 1);
      tails.insert(tail);
    }
  }
  return tails;
}

}  // namespace

std::vector<Refusal> KernelCitationForm(const SourceTree &tree) {
  return CompareCounts(
      tree, CountsOf(FilesWithProse(tree), CountKernelCitations),
      {.list = "tools/repo_shape_kernel_citations.txt",
       .what = "line(s) with a kernel citation by line or a path on a "
               "developer's machine",
       .fix = "cite path:symbol and the kernel version (Linux vX.Y.Z), no "
              "line; never a host path; a QEMU line citation is followed by "
              "its version, written QEMU vX.Y.Z",
       .rule = kKernelRule});
}

std::vector<Refusal> KernelFactPins(const SourceTree &tree) {
  std::vector<Refusal> refusals;
  std::vector<KnownComments> known = ReadKnownComments(tree, refusals);
  std::vector<KernelComment> formless;
  for (KernelComment &comment : KernelComments(tree)) {
    PinForm form = FormOf(comment.text);
    if (form == PinForm::kNone) {
      formless.push_back(std::move(comment));
    } else if (form == PinForm::kEmptyRead) {
      refusals.emplace_back(
          Phrase::About(PlaceOf(comment),
                        "has `Read, not pinned:` with nothing after it"),
          Phrase("say what goes wrong if the kernel changes, or `nothing rests "
                 "on it`; keep the reference"),
          kPinsRule);
    } else if (form == PinForm::kBadPinned) {
      refusals.emplace_back(
          Phrase::About(PlaceOf(comment),
                        "has `Pinned:` with no case name, or with names that "
                        "run over a line break or end in a comma"),
          Phrase("the names of `Pinned:` go on its one line, `Suite.Case, "
                 "Suite.Case`, which //tools:kernel_pins_test reads; keep the "
                 "reference"),
          kPinsRule);
    }
  }
  for (const KernelComment &comment : NotCounted(formless, known)) {
    refusals.emplace_back(
        Phrase::About(PlaceOf(comment), "cites ",
                      absl::StrJoin(comment.facts, " "),
                      " and has neither `Pinned: Suite.Case` nor `Read, not "
                      "pinned: WHAT`"),
        Phrase("keep the reference, and add `Pinned: Suite.Case` (a case that "
               "runs the fact without dcfs) or `Read, not pinned: WHAT` (what "
               "goes wrong if the kernel changes, or `nothing rests on it`)"),
        kPinsRule);
  }
  for (const KnownComments &row : known) {
    if (row.count == 0) continue;
    refusals.emplace_back(
        Phrase::About(kPinsList, "lists ", row.count, " more for ", row.path,
                      " than it has comments without a form of ",
                      absl::StrJoin(row.facts, " "),
                      " (the list only shrinks)"),
        Phrase("lower the count of the row, or delete it; if a comment lost "
               "its citation, keep the reference where it helps a reader"),
        kPinsRule);
  }
  return refusals;
}

std::vector<Refusal> RepoLineCitations(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kNotRead(
      R"(third_party/.*|(?:.*/)?captures/.*|docs/plan/notes/.*review-.*)");
  absl::flat_hash_set<std::string_view> tails = TailsOfPaths(tree);
  std::vector<SourceFile> files = FilesWithProse(tree);
  std::erase_if(files, [](const SourceFile &file) {
    return IsReport(file.path) || RE2::FullMatch(file.path, *kNotRead);
  });
  auto count_lines = [&tails](const SourceFile &file) {
    return static_cast<int>(absl::c_count_if(
        ReadProse(file.path, file.text), [&tails](const auto &line) {
          return absl::c_any_of(PathsCitedByLine(line.second),
                                [&tails](const std::string &path) {
                                  return tails.contains(path);
                                });
        }));
  };
  return CompareCounts(
      tree, CountsOf(files, count_lines),
      {.list = "tools/repo_shape_line_citations.txt",
       .what = "line(s) citing a line of a file of this repository",
       .fix = "cite the file and a symbol (path:Symbol, or "
              "path:heading-anchor for Markdown), not a line",
       .rule = Rule("docs/rules/style/cite-by-symbol.md")});
}

}  // namespace dcfs
