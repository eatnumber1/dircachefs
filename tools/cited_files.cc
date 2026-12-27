// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/cited_files.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr Rule kList("tools/cited_files_allow.txt");

constexpr std::string_view kPageEnding = ".md";

bool IsThere(const absl::btree_set<std::string> &tracked,
             const std::string &path) {
  auto next = tracked.lower_bound(path);
  return next != tracked.end() && absl::StartsWith(*next, path);
}

// The comment of a line of a source, or "" if it has none.
std::string_view CommentOf(std::string_view line) {
  static const absl::NoDestructor<RE2> kComment(R"((?:^|\s)(?://+|#+)\s(.*))");
  std::string_view comment;
  RE2::PartialMatch(line, *kComment, &comment);
  return comment;
}

void AddMentions(std::string_view text, std::vector<std::string> &mentions) {
  // What is before the path tells ours from a label (//tools), a path of a
  // guest (/test) and one of another tree (linux/tools); only the target of a
  // link of a page is ours with a slash first. A link to a shared rule has the
  // rule's path in groundrules.
  static const absl::NoDestructor<RE2> kMention(
      "(?:^|[\\s(\\[\"'`|,;=]|\\]\\(/|"
      "https://github[.]com/eatnumber1/groundrules/blob/main/)"
      "((?:\\.github|bedrock|bench|dcfs|docs|examples|formal|fusewire|man|test|"
      "third_party|tools)/[\\w./+-]*)");
  static const absl::NoDestructor<RE2> kIsPath(R"(.*/.*(?:/.*|\.\w+))");
  std::string_view mention;
  while (RE2::FindAndConsume(&text, *kMention, &mention)) {
    while (absl::ConsumeSuffix(&mention, ".") ||
           absl::ConsumeSuffix(&mention, "/") ||
           absl::ConsumeSuffix(&mention, "-")) {
    }
    if (RE2::FullMatch(mention, *kIsPath)) mentions.emplace_back(mention);
  }
}

struct Allowed {
  absl::btree_set<std::string> paths;
  std::vector<Refusal> problems;
};

Allowed ReadAllowed(std::string_view allowlist) {
  static const absl::NoDestructor<RE2> kLine(R"((\S+) \| \S.*)");
  Allowed allowed;
  for (std::string_view line : absl::StrSplit(allowlist, '\n')) {
    if (absl::StripAsciiWhitespace(line).empty() || line.front() == '#') {
      continue;
    }
    std::string path;
    if (RE2::FullMatch(line, *kLine, &path)) {
      allowed.paths.insert(path);
    } else {
      allowed.problems.emplace_back(
          Phrase("a line is not `PATH | REASON`: ", line),
          Phrase("write the path, ` | ` and why it is named"), kList);
    }
  }
  return allowed;
}

}  // namespace

bool CitesAreJudged(std::string_view path) {
  static const absl::NoDestructor<RE2> kLeftOut(
      "docs/plan/.*|third_party/.*|(?:.*/)?(?:testdata|fixtures|captures)/.*|"
      "tools/.*_test\\.\\w+");
  static const absl::NoDestructor<RE2> kRead(
      ".*\\.(?:md|cc|h|c|sh|py|bzl|bazel|yml|yaml)|.*/init");
  return RE2::FullMatch(path, *kRead) && !RE2::FullMatch(path, *kLeftOut);
}

std::vector<std::string> CitedFiles(const TextFile &file) {
  bool page = absl::EndsWith(file.path, kPageEnding);
  std::vector<std::string> mentions;
  for (std::string_view line : absl::StrSplit(file.text, '\n')) {
    AddMentions(page ? line : CommentOf(line), mentions);
  }
  return mentions;
}

std::vector<Refusal> CitedFilesProblems(
    const std::vector<TextFile> &files,
    const absl::btree_set<std::string> &tracked, std::string_view allowlist) {
  Allowed allowed = ReadAllowed(allowlist);
  std::vector<Refusal> problems = std::move(allowed.problems);
  absl::btree_set<std::string> named;
  for (const TextFile &file : files) {
    std::vector<std::string> mentions = CitedFiles(file);
    for (const std::string &path :
         absl::btree_set<std::string>(mentions.begin(), mentions.end())) {
      named.insert(path);
      if (IsThere(tracked, path) || allowed.paths.contains(path)) continue;
      problems.emplace_back(
          Phrase("a mention in ", file.path, " names ", path,
                 ", which is no file of this repository"),
          Phrase("name the file that took its place, or take the mention out"),
          kList);
    }
  }
  for (const std::string &path : allowed.paths) {
    if (IsThere(tracked, path)) {
      problems.emplace_back(
          Phrase("the list allows ", path, ", which is there"),
          Phrase("delete its line"), kList);
    } else if (!named.contains(path)) {
      problems.emplace_back(
          Phrase("the list allows ", path, ", which nothing names"),
          Phrase("delete its line"), kList);
    }
  }
  return problems;
}

}  // namespace dcfs
