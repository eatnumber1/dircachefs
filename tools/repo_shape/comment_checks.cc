// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/comment_checks.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/citations.h"
#include "tools/repo_shape/comment_text.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr Rule kNamesRule("docs/rules/style/no-step-numbers-in-comments.md");

using Words = absl::flat_hash_set<std::string>;

std::vector<SourceFile> FilesWithComments(const SourceTree &tree) {
  absl::btree_set<std::string> exempt = UnmodifiedCopies(tree);
  return FilesOf(tree, [&exempt](std::string_view path) {
    return HasKnownComments(path) && !exempt.contains(path);
  });
}

int CountStepNumbers(const SourceFile &file) {
  static const absl::NoDestructor<RE2> kStep(
      R"(\b[Ss]teps?\s+\d+\.\d+[a-z]?\b)");
  return static_cast<int>(absl::c_count_if(
      ReadComments(file.path, file.text), [](const auto &line) {
        return RE2::PartialMatch(line.second.text, *kStep);
      }));
}

// Whether a comment of these lines is too long to stand above code.
bool IsTooLong(const std::vector<std::string_view> &block) {
  constexpr int kMaxLines = 10;
  constexpr int kMaxLinesOfCitations = 20;
  int counted = 0;
  int citations = 0;
  for (std::string_view line : block) {
    if (absl::StrContains(line, "SPDX-License-Identifier") ||
        line.starts_with("#!")) {
      continue;
    }
    ++counted;
    if (HasCitation(line)) ++citations;
  }
  return counted > (citations * 2 > counted ? kMaxLinesOfCitations : kMaxLines);
}

int CountLongBlocks(const SourceFile &file) {
  std::vector<std::string_view> lines = absl::StrSplit(file.text, '\n');
  CommentLines comments = ReadComments(file.path, file.text);
  int count = 0;
  std::vector<std::string_view> block;
  int number = 0;
  for (std::string_view line : lines) {
    ++number;
    auto comment = comments.find(number);
    if (comment != comments.end() && comment->second.alone) {
      block.push_back(comment->second.text);
      continue;
    }
    if (!absl::StripAsciiWhitespace(line).empty() && IsTooLong(block)) ++count;
    block.clear();
  }
  return count;
}

void AddWords(std::string_view text, Words &words) {
  for (std::string_view word :
       absl::StrSplit(text, absl::ByAsciiWhitespace(), absl::SkipEmpty())) {
    words.emplace(word);
  }
}

// `text` with a space for each character that no name has.
std::string NamesAlone(std::string text) {
  for (char &c : text) {
    if (!absl::ascii_isalnum(static_cast<unsigned char>(c)) && c != '_') {
      c = ' ';
    }
  }
  return text;
}

// The names that our code has, and those of our files.
Words NamesOfTheCode(const SourceTree &tree) {
  Words words;
  for (const auto &[path, text] : tree.files()) {
    std::string_view name = BaseName(path);
    words.emplace(name);
    AddWords(NamesAlone(std::string(name)), words);
    if (text.has_value() &&
        (HasKnownComments(path) || path.ends_with(".proto") ||
         path.ends_with(".tla"))) {
      AddWords(NamesAlone(WithoutCommentsOf(path, *text)), words);
    }
  }
  // The names of absl::StatusCode, which a comment writes without their class.
  for (std::string_view code :
       {"AlreadyExists", "DataLoss", "DeadlineExceeded", "FailedPrecondition",
        "InvalidArgument", "NotFound", "OutOfRange", "PermissionDenied",
        "ResourceExhausted"}) {
    words.emplace(code);
  }
  return words;
}

// The CamelCase names of `comment`.
std::vector<std::string> CamelCaseNames(std::string_view comment) {
  static const absl::NoDestructor<RE2> kCamelCase("(?:[A-Z][a-z0-9]+){2,}");
  std::string text = NamesAlone(std::string(comment));
  std::vector<std::string> names =
      absl::StrSplit(text, absl::ByChar(' '), absl::SkipEmpty());
  std::erase_if(names, [](const std::string &name) {
    return !RE2::FullMatch(name, *kCamelCase);
  });
  return names;
}

// The names of tools/comment_names_outside.txt, by line number: each is
// followed by a tab and where it comes from.
struct OutsideNames {
  absl::btree_map<int, std::string> by_line;
  std::vector<Refusal> refusals;
};

constexpr std::string_view kOutsideNames = "tools/comment_names_outside.txt";

OutsideNames ReadOutsideNames(const SourceTree &tree) {
  OutsideNames names;
  int number = 0;
  for (std::string_view line :
       TextLines(tree.Text(kOutsideNames).value_or(""))) {
    ++number;
    if (absl::StripAsciiWhitespace(line).empty() || line.starts_with('#')) {
      continue;
    }
    std::pair<std::string_view, std::string_view> row =
        absl::StrSplit(line, absl::MaxSplits('\t', 1));
    names.by_line[number] = absl::StripAsciiWhitespace(row.first);
    if (!absl::StripAsciiWhitespace(row.second).empty()) continue;
    names.refusals.emplace_back(
        Phrase::About(absl::StrCat(kOutsideNames, ":", number),
                      "row has no source (NAME<tab>where it comes from)"),
        Phrase("write the project or file the name comes from after a tab"),
        kNamesRule);
  }
  return names;
}

// A name in a comment, and where it is.
struct NameInComment {
  std::string name;
  std::string place;
};

// The names in the comments of our C and C++.
std::vector<NameInComment> NamesInComments(const SourceTree &tree) {
  std::vector<NameInComment> names;
  for (const SourceFile &file : FilesWithComments(tree)) {
    if (file.path.starts_with("third_party/") ||
        !(IsCxxFile(file.path) || file.path.ends_with(".c"))) {
      continue;
    }
    for (const auto &[number, line] : ReadComments(file.path, file.text)) {
      for (std::string &name : CamelCaseNames(line.text)) {
        names.push_back({.name = std::move(name),
                         .place = absl::StrCat(file.path, ":", number)});
      }
    }
  }
  return names;
}

}  // namespace

std::vector<Refusal> StepNumbersInComments(const SourceTree &tree) {
  return CompareCounts(
      tree, CountsOf(FilesWithComments(tree), CountStepNumbers),
      {.list = "tools/repo_shape_step_numbers.txt",
       .what = "comment line(s) naming a plan step",
       .fix = "delete the step number from the comment; the commit names the "
              "step",
       .rule = kNamesRule});
}

std::vector<Refusal> LongCommentBlocks(const SourceTree &tree) {
  return CompareCounts(
      tree, CountsOf(FilesWithComments(tree), CountLongBlocks),
      {.list = "tools/repo_shape_comment_blocks.txt",
       .what = "comment block(s) over 10 lines above code",
       .fix = "cut the comment to the non-obvious why and move the longer "
              "reasoning to docs/design.md",
       .rule = Rule("docs/rules/style/comments-length.md")});
}

std::vector<Refusal> CommentNames(const SourceTree &tree) {
  Words words = NamesOfTheCode(tree);
  auto [outside, refusals] = ReadOutsideNames(tree);
  for (const auto &[number, name] : outside) words.insert(name);
  Words used;
  for (const auto &[name, place] : NamesInComments(tree)) {
    used.insert(name);
    if (words.contains(name)) continue;
    refusals.emplace_back(
        Phrase::About(place, "names ", name,
                      ", which exists nowhere in the code"),
        Phrase("name what does this now, or drop the name; a name from "
               "another project goes in ",
               kOutsideNames, " with its source"),
        kNamesRule);
  }
  for (const auto &[number, name] : outside) {
    if (used.contains(name)) continue;
    refusals.emplace_back(
        Phrase::About(absl::StrCat(kOutsideNames, ":", number), "lists ", name,
                      ", which no comment names"),
        Phrase("delete the row"), kNamesRule);
  }
  return refusals;
}

}  // namespace dcfs
