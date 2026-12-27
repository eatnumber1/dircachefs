// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/pinned_guides.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// A heading of a guide. The text of its section is from `start` to `end`, the
// next heading of its level or a higher one.
struct Heading {
  int level = 0;
  std::string anchor;  // empty if it has none
  std::string title;
  size_t start = 0;
  // Where the text before the heading ends: the anchors above it are its own.
  size_t before = 0;
  size_t end = 0;
};

void SetEnds(size_t text_size, std::vector<Heading> &headings) {
  for (size_t i = 0; i < headings.size(); ++i) {
    headings[i].end = text_size;
    for (size_t next = i + 1; next < headings.size(); ++next) {
      if (headings[next].level > headings[i].level) continue;
      headings[i].end = headings[next].before;
      break;
    }
  }
}

// The text of an HTML element, without tags and with the entities that the
// guide's headings have, on one line.
std::string PlainHtml(std::string_view html) {
  static const absl::NoDestructor<RE2> kTag("<[^>]*>");
  std::string text(html);
  RE2::GlobalReplace(&text, *kTag, "");
  text = absl::StrReplaceAll(text, {{"&amp;", "&"},
                                    {"&lt;", "<"},
                                    {"&gt;", ">"},
                                    {"&quot;", "\""},
                                    {"&#39;", "'"},
                                    {"&nbsp;", " "}});
  absl::RemoveExtraAsciiWhitespace(&text);
  return text;
}

std::vector<Heading> HtmlHeadings(std::string_view text) {
  static const absl::NoDestructor<RE2> kOpening(R"((<h([1-6])\b([^>]*)>))");
  static const absl::NoDestructor<RE2> kId(R"re(\bid="([^"]+)")re");
  std::vector<Heading> headings;
  std::string_view rest = text;
  std::string_view tag;
  std::string_view attributes;
  int level = 0;
  while (RE2::FindAndConsume(&rest, *kOpening, &tag, &level, &attributes)) {
    size_t close = rest.find(absl::StrCat("</h", level, ">"));
    if (close == std::string_view::npos) continue;
    size_t start = text.size() - rest.size() - tag.size();
    Heading heading = {.level = level,
                       .anchor = "",
                       .title = PlainHtml(rest.substr(0, close)),
                       .start = start,
                       .before = start,
                       .end = 0};
    RE2::PartialMatch(attributes, *kId, &heading.anchor);
    headings.push_back(std::move(heading));
    rest.remove_prefix(close);
  }
  SetEnds(text.size(), headings);
  return headings;
}

std::string PrimaryAnchor(const std::vector<std::string> &anchors) {
  static const absl::NoDestructor<RE2> kNumbered(R"(s\d.*)");
  for (const std::string &anchor : anchors) {
    if (RE2::FullMatch(anchor, *kNumbered)) return anchor;
  }
  return anchors.empty() ? "" : anchors.front();
}

// The text of a Markdown heading without its links, escapes and code spans.
std::string PlainMarkdown(std::string_view markdown) {
  static const absl::NoDestructor<RE2> kLink(R"(\[([^\]]*)\]\([^)]*\))");
  static const absl::NoDestructor<RE2> kEscape(R"(\\(.))");
  std::string text(markdown);
  RE2::GlobalReplace(&text, *kLink, R"(\1)");
  RE2::GlobalReplace(&text, *kEscape, R"(\1)");
  return absl::StrReplaceAll(text, {{"`", ""}, {"\u2026", "..."}});
}

std::vector<Heading> MarkdownHeadings(std::string_view text) {
  static const absl::NoDestructor<RE2> kHeading("(#{1,6}) +(.+?) *");
  static const absl::NoDestructor<RE2> kAnchor(R"re(<a id="([^"]+)"></a>)re");
  std::vector<Heading> headings;
  // The anchors since the last line of text, and where the first one starts.
  std::vector<std::string> anchors;
  size_t first_anchor = 0;
  bool fenced = false;
  size_t next_line = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    size_t start = next_line;
    next_line += line.size() + 1;
    if (absl::StripLeadingAsciiWhitespace(line).starts_with("```")) {
      fenced = !fenced;
      anchors.clear();
      continue;
    }
    if (fenced) continue;
    std::string_view marks;
    std::string_view title;
    std::string anchor;
    if (RE2::FullMatch(line, *kHeading, &marks, &title)) {
      headings.push_back({.level = static_cast<int>(marks.size()),
                          .anchor = PrimaryAnchor(anchors),
                          .title = PlainMarkdown(title),
                          .start = start,
                          .before = anchors.empty() ? start : first_anchor,
                          .end = 0});
      anchors.clear();
    } else if (RE2::FullMatch(line, *kAnchor, &anchor)) {
      if (anchors.empty()) first_anchor = start;
      anchors.push_back(anchor);
    } else if (!absl::StripAsciiWhitespace(line).empty()) {
      anchors.clear();
    }
  }
  SetEnds(text.size(), headings);
  return headings;
}

std::vector<Heading> Headings(const PinnedGuide &guide, std::string_view text) {
  return guide.html ? HtmlHeadings(text) : MarkdownHeadings(text);
}

// Whether a Markdown heading is a part of the section above it: "2.1.1
// Definition", or "Arrays Pros" in the Shell guide.
bool IsPart(const Heading &heading) {
  constexpr int kPartLevel = 4;
  static const absl::NoDestructor<RE2> kPart(
      "(?:.* )?(?:Definition|Pros|Cons|Decision)");
  return heading.level >= kPartLevel && RE2::FullMatch(heading.title, *kPart);
}

bool IsSection(const PinnedGuide &guide, const Heading &heading) {
  constexpr int kLowestHtmlLevel = 3;
  if (heading.anchor.empty() || heading.level < 2) return false;
  return guide.html ? heading.level <= kLowestHtmlLevel : !IsPart(heading);
}

}  // namespace

const PinnedGuide *absl_nullable FindPinnedGuide(std::string_view key) {
  for (const PinnedGuide &guide : kPinnedGuides) {
    if (guide.key == key) return &guide;
  }
  return nullptr;
}

std::vector<GuideSection> GuideSections(const PinnedGuide &guide,
                                        std::string_view text) {
  std::vector<GuideSection> sections;
  for (const Heading &heading : Headings(guide, text)) {
    if (!IsSection(guide, heading)) continue;
    sections.push_back({.anchor = heading.anchor, .title = heading.title});
  }
  return sections;
}

std::optional<std::string> GuideSectionText(const PinnedGuide &guide,
                                            std::string_view text,
                                            std::string_view anchor) {
  std::vector<Heading> headings = Headings(guide, text);
  auto found = absl::c_find_if(headings, [anchor](const Heading &heading) {
    return heading.anchor == anchor;
  });
  if (found == headings.end() || anchor.empty()) return std::nullopt;
  std::string_view section =
      text.substr(found->start, found->end - found->start);
  return absl::StrCat(absl::StripTrailingAsciiWhitespace(section), "\n");
}

}  // namespace dcfs
