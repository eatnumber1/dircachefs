// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/markdown_text.h"

#include <cstddef>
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
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

size_t RunLength(std::string_view text, size_t begin) {
  size_t end = text.find_first_not_of('`', begin);
  return (end == std::string_view::npos ? text.size() : end) - begin;
}

// Makes the characters of `text` from `begin` to `end` spaces, but for the
// newlines.
void Blank(std::string &text, size_t begin, size_t end) {
  for (size_t i = begin; i < end; ++i) {
    if (text[i] != '\n') text[i] = ' ';
  }
}

int CountFirstPersonLinesOfBlock(const std::vector<std::string_view> &block) {
  static const absl::NoDestructor<RE2> kQuote(R"(("[^"]*"))");
  static const absl::NoDestructor<RE2> kFirstPerson(
      R"(\b(?:I|[Ww]e|[Oo]ur|[Uu]s)\b(?:[^/-]|$))");
  std::string text = absl::StrJoin(block, "\n");
  for (const CodeSpan &span : CodeSpans(text)) {
    Blank(text, span.begin, span.end);
  }
  std::string masked = text;
  std::string_view rest = text;
  std::string_view quote;
  while (RE2::FindAndConsume(&rest, *kQuote, &quote)) {
    size_t begin = static_cast<size_t>(quote.data() - text.data());
    Blank(masked, begin, begin + quote.size());
  }
  std::vector<std::string_view> lines = absl::StrSplit(masked, '\n');
  return static_cast<int>(absl::c_count_if(lines, [](std::string_view line) {
    return RE2::PartialMatch(line, *kFirstPerson);
  }));
}

// A line that starts with a run of three or more of a fence's character.
struct Fence {
  std::string_view run;
  std::string_view info;  // what follows it
};

std::optional<Fence> FenceOf(std::string_view line) {
  static const absl::NoDestructor<RE2> kFence(R"([ \t]*(`{3,}|~{3,})(.*))");
  Fence fence;
  if (!RE2::FullMatch(line, *kFence, &fence.run, &fence.info)) {
    return std::nullopt;
  }
  fence.info = absl::StripAsciiWhitespace(fence.info);
  return fence;
}

// Outside a fence, a line that holds a backtick after its run is a code span.
bool Opens(const Fence &fence) {
  return fence.run.front() != '`' || !absl::StrContains(fence.info, '`');
}

bool Closes(const Fence &fence, std::string_view open) {
  return fence.info.empty() && fence.run.starts_with(open);
}

// Whether `line` is a bullet whose marker is not `-`.
bool IsOtherBullet(std::string_view line) {
  static const absl::NoDestructor<RE2> kBullet(
      R"([\s>]*[*+](?:[ \t]+\S.*|[ \t]*))");
  static const absl::NoDestructor<RE2> kHorizontalRule(
      R"([\s>]*\*(?:[ \t]*\*){2,}\s*)");
  return RE2::FullMatch(line, *kBullet) &&
         !RE2::FullMatch(line, *kHorizontalRule);
}

}  // namespace

std::vector<MarkdownLine> MarkdownLines(std::string_view text) {
  std::vector<MarkdownLine> lines;
  bool fenced = false;
  for (std::string_view line : TextLines(text)) {
    std::string_view start = absl::StripLeadingAsciiWhitespace(line);
    bool fence = start.starts_with("```") || start.starts_with("~~~");
    lines.push_back({.text = line, .fenced = fenced || fence});
    if (fence) fenced = !fenced;
  }
  return lines;
}

std::vector<CodeSpan> CodeSpans(std::string_view text) {
  std::vector<CodeSpan> spans;
  size_t begin = text.find('`');
  while (begin != std::string_view::npos) {
    size_t opening = RunLength(text, begin);
    size_t closing = text.find('`', begin + opening);
    while (closing != std::string_view::npos &&
           RunLength(text, closing) != opening) {
      closing = text.find('`', closing + RunLength(text, closing));
    }
    size_t next = begin + opening;
    if (closing != std::string_view::npos) {
      next = closing + opening;
      spans.push_back({.begin = begin, .end = next});
    }
    begin = text.find('`', next);
  }
  return spans;
}

int CountSplitCodeSpans(std::string_view text) {
  std::vector<std::vector<std::string_view>> paragraphs;
  paragraphs.emplace_back();
  for (const MarkdownLine &line : MarkdownLines(text)) {
    if (line.fenced || absl::StripAsciiWhitespace(line.text).empty() ||
        line.text.starts_with('|')) {
      paragraphs.emplace_back();
    } else {
      paragraphs.back().push_back(line.text);
    }
  }
  int count = 0;
  for (const std::vector<std::string_view> &paragraph : paragraphs) {
    std::string joined = absl::StrJoin(paragraph, "\n");
    count += static_cast<int>(
        absl::c_count_if(CodeSpans(joined), [&joined](const CodeSpan &span) {
          return joined.find('\n', span.begin) < span.end;
        }));
  }
  return count;
}

int CountMarkdownFormProblems(std::string_view text) {
  int count = 0;
  std::string_view open;  // the fence that the lines are in
  for (std::string_view line : TextLines(text)) {
    std::optional<Fence> fence = FenceOf(line);
    if (!open.empty()) {
      if (fence.has_value() && Closes(*fence, open)) open = {};
    } else if (fence.has_value() && Opens(*fence)) {
      open = fence->run;
      if (fence->info.empty()) ++count;
    } else if (IsOtherBullet(line)) {
      ++count;
    }
  }
  return count;
}

int CountFirstPersonLines(std::string_view text) {
  // A list item, a heading or a row of a table starts a block of its own.
  static const absl::NoDestructor<RE2> kBlockStart(
      R"(^\s*(?:[-*+]|\d+\.)\s|^#|^\|)");
  std::vector<std::vector<std::string_view>> blocks;
  blocks.emplace_back();
  for (const MarkdownLine &line : MarkdownLines(text)) {
    bool prose = !line.fenced && !absl::StripAsciiWhitespace(line.text).empty();
    if (!prose || RE2::PartialMatch(line.text, *kBlockStart)) {
      blocks.emplace_back();
    }
    if (prose) blocks.back().push_back(line.text);
  }
  int count = 0;
  for (const std::vector<std::string_view> &block : blocks) {
    count += CountFirstPersonLinesOfBlock(block);
  }
  return count;
}

std::vector<std::string_view> MarkdownHeadings(std::string_view text) {
  static const absl::NoDestructor<RE2> kHeading(
      R"(#{1,6} \s*(.*?)(?:\s+#+)?\s*)");
  std::vector<std::string_view> headings;
  std::string_view heading;
  for (const MarkdownLine &line : MarkdownLines(text)) {
    if (!line.fenced && RE2::FullMatch(line.text, *kHeading, &heading)) {
      headings.push_back(heading);
    }
  }
  return headings;
}

absl::btree_set<std::string> MarkdownAnchors(std::string_view text) {
  static const absl::NoDestructor<RE2> kPunctuation(R"([^\w\- ])");
  static const absl::NoDestructor<RE2> kAnchor(R"re(<a id="([^"]+)")re");
  absl::btree_set<std::string> anchors;
  for (std::string_view heading : MarkdownHeadings(text)) {
    std::string slug = absl::AsciiStrToLower(heading);
    RE2::GlobalReplace(&slug, *kPunctuation, "");
    absl::c_replace(slug, ' ', '-');
    std::string anchor = slug;
    for (int i = 1; !anchors.insert(anchor).second; ++i) {
      anchor = absl::StrCat(slug, "-", i);
    }
  }
  std::string anchor;
  for (const MarkdownLine &line : MarkdownLines(text)) {
    std::string_view rest = line.fenced ? "" : line.text;
    while (RE2::FindAndConsume(&rest, *kAnchor, &anchor)) {
      anchors.insert(anchor);
    }
  }
  return anchors;
}

std::vector<MarkdownLink> MarkdownLinks(std::string_view text) {
  static const absl::NoDestructor<RE2> kLink(R"(\[[^\]]*\]\(([^)\s]+)\))");
  std::vector<MarkdownLink> links;
  std::string_view rest = text;
  std::string_view target;
  while (RE2::FindAndConsume(&rest, *kLink, &target)) {
    std::string_view before =
        text.substr(0, static_cast<size_t>(target.data() - text.data()));
    links.push_back(
        {.target = target,
         .line = static_cast<int>(absl::c_count(before, '\n')) + 1});
  }
  return links;
}

std::optional<std::string> LinkedPath(std::string_view from,
                                      std::string_view target) {
  static const absl::NoDestructor<RE2> kSharedRule(
      "https://github[.]com/eatnumber1/groundrules/blob/[^/]+(/docs/rules/.*)");
  RE2::FullMatch(target, *kSharedRule, &target);
  static const absl::NoDestructor<RE2> kElsewhere("^(?:#|[a-z][a-z0-9+.-]*:)");
  if (RE2::PartialMatch(target, *kElsewhere)) return std::nullopt;
  std::vector<std::string_view> path;
  if (!target.starts_with('/')) {
    path = absl::StrSplit(from, '/');
    path.pop_back();
  }
  for (std::string_view part :
       absl::StrSplit(target.substr(0, target.find('#')), '/')) {
    if (part == ".." && !path.empty() && path.back() != "..") {
      path.pop_back();
    } else if (!part.empty() && part != ".") {
      path.push_back(part);
    }
  }
  return absl::StrJoin(path, "/");
}

}  // namespace dcfs
