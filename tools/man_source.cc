// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/man_source.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

constexpr std::string_view kFence = "```";
constexpr size_t kMaxHeadingLevel = 6;  // markdown has no deeper one
constexpr size_t kMaxSectionLevel = 3;  // deeper headings belong to a section
constexpr size_t kDocumentLevel = 1;    // it has all the sections below it
constexpr size_t kMaxColumns = 3;
constexpr size_t kHeaderRows = 2;  // a table's titles and the rule below them

struct Heading {
  size_t level = 0;
  std::string_view title;
};

struct Section {
  size_t level = 0;
  std::vector<std::string_view> body;
};

// Follows the lines of a text in order and says which are code.
class CodeBlocks {
 public:
  // Whether `line`, the next one, is in a code block. The fence that opens a
  // block is in it, the one that closes it is not; neither is ever a heading
  // or a row of a table.
  bool Contains(std::string_view line) {
    if (absl::StartsWith(line, kFence)) inside_ = !inside_;
    return inside_;
  }

 private:
  bool inside_ = false;
};

std::optional<Heading> ParseHeading(std::string_view line) {
  std::string_view title = line;
  while (absl::ConsumePrefix(&title, "#")) {
  }
  size_t level = line.size() - title.size();
  if (level == 0 || level > kMaxHeadingLevel) return std::nullopt;
  if (!absl::ConsumePrefix(&title, " ")) return std::nullopt;
  return Heading{.level = level, .title = title};
}

// The sections of the text by title; the last one of a title counts.
absl::flat_hash_map<std::string_view, Section> ParseSections(
    std::string_view manual) {
  absl::flat_hash_map<std::string_view, Section> sections;
  std::optional<std::string_view> document;  // its title
  Section *current = nullptr;
  CodeBlocks code;
  for (std::string_view line : absl::StrSplit(manual, '\n')) {
    bool in_code = code.Contains(line);
    std::optional<Heading> heading = ParseHeading(line);
    bool starts_section =
        !in_code && heading.has_value() && heading->level <= kMaxSectionLevel;
    if (starts_section) {
      std::string_view title = absl::StripAsciiWhitespace(heading->title);
      // A later insertion may move the sections, but it also sets `current`.
      current = &sections[title];
      *current = {.level = heading->level, .body = {}};
      if (heading->level == kDocumentLevel) document = title;
    } else if (current != nullptr) {
      current->body.push_back(line);
    }
    if (document.has_value()) {
      Section &whole = sections[*document];
      if (&whole != current) whole.body.push_back(line);
    }
  }
  return sections;
}

std::string_view StripAll(std::string_view text, char c) {
  while (!text.empty() && text.front() == c) text.remove_prefix(1);
  while (!text.empty() && text.back() == c) text.remove_suffix(1);
  return text;
}

std::vector<std::string_view> Cells(std::string_view row) {
  std::vector<std::string_view> cells =
      absl::StrSplit(StripAll(absl::StripAsciiWhitespace(row), '|'), '|');
  for (std::string_view &cell : cells) cell = absl::StripAsciiWhitespace(cell);
  return cells;
}

// Man pages document options as a definition list, not a table: appends the
// rows of `table` to `lines` as one.
absl::Status AppendDefinitions(std::span<const std::string_view> table,
                               std::vector<std::string> &lines) {
  if (table.empty()) return absl::OkStatus();
  std::vector<std::string_view> titles = Cells(table.front());
  if (titles.size() > kMaxColumns) {
    return InvalidArgumentErrorBuilder() << "table with more than three "
                                            "columns: "
                                         << absl::StrJoin(titles, " | ");
  }
  bool is_option = titles.front() == "Option";
  for (size_t i = kHeaderRows; i < table.size(); ++i) {
    std::vector<std::string_view> cells = Cells(table[i]);
    std::string_view name = cells.front();
    if (absl::StartsWith(name, "`--") || is_option) {
      name = StripAll(name, '`');
    }
    std::string term = absl::StrCat("**", name, "**");
    if (cells.size() == kMaxColumns) {
      std::string_view default_value = cells[1];
      if (default_value == "(required)") {
        absl::StrAppend(&term, " (required)");
      } else if (!default_value.empty()) {
        absl::StrAppend(&term, " (default: ", default_value, ")");
      }
    }
    lines.push_back(term);
    lines.push_back(absl::StrCat(":   ", cells.back()));
    lines.emplace_back();
  }
  return absl::OkStatus();
}

// The body of `section` as the page has it, its own heading being of level 1.
absl::StatusOr<std::string> PageText(const Section &section) {
  std::string body = absl::StrJoin(section.body, "\n");
  std::vector<std::string> lines;
  std::vector<std::string_view> table;
  CodeBlocks code;
  for (std::string_view line : absl::StrSplit(StripAll(body, '\n'), '\n')) {
    bool in_code = code.Contains(line);
    if (!in_code && absl::StartsWith(line, "|")) {
      table.push_back(line);
      continue;
    }
    RETURN_IF_ERROR(AppendDefinitions(table, lines));
    table.clear();
    std::optional<Heading> heading = ParseHeading(line);
    if (!in_code && heading.has_value()) {
      lines.push_back(
          absl::StrCat(std::string(heading->level - (section.level - 1), '#'),
                       " ", heading->title));
    } else {
      lines.emplace_back(line);
    }
  }
  RETURN_IF_ERROR(AppendDefinitions(table, lines));
  return absl::StrJoin(lines, "\n");
}

// What lies between the first `open` and the next `close` after it.
std::optional<std::string_view> Between(std::string_view text,
                                        std::string_view open,
                                        std::string_view close) {
  size_t start = text.find(open);
  if (start == std::string_view::npos) return std::nullopt;
  text.remove_prefix(start + open.size());
  size_t end = text.find(close);
  if (end == std::string_view::npos) return std::nullopt;
  return text.substr(0, end);
}

// What the first code block of `text` holds; its fence may name a language.
std::optional<std::string_view> FirstCodeBlock(std::string_view text) {
  std::optional<std::string_view> block = Between(text, kFence, "\n```");
  if (!block.has_value()) return std::nullopt;
  size_t end_of_fence = block->find('\n');
  if (end_of_fence == std::string_view::npos) return std::nullopt;
  return block->substr(end_of_fence + 1);
}

}  // namespace

absl::StatusOr<std::string> ManSource(std::string_view manual,
                                      std::string_view version_header,
                                      std::span<const std::string> titles) {
  std::optional<std::string_view> version =
      Between(version_header, "kVersion[] = \"", "\"");
  if (!version.has_value()) {
    return InvalidArgumentErrorBuilder() << "no kVersion in the header";
  }
  absl::flat_hash_map<std::string_view, Section> sections =
      ParseSections(manual);
  std::vector<std::string_view> missing;
  for (const std::string &title : titles) {
    if (!sections.contains(title)) missing.push_back(title);
  }
  if (!missing.empty()) {
    return InvalidArgumentErrorBuilder()
           << "the manual has no section(s): " << absl::StrJoin(missing, ", ");
  }
  std::string page = absl::StrCat(
      "% dcfs(8) dcfs ", *version, " | System Administration\n\n",
      "# NAME\n\ndcfs - write-through FUSE metadata cache in SQLite\n\n");
  for (const std::string &title : titles) {
    const Section &section = sections[title];
    if (title == "Usage") {
      std::string body = absl::StrJoin(section.body, "\n");
      std::optional<std::string_view> synopsis = FirstCodeBlock(body);
      if (!synopsis.has_value()) {
        return InvalidArgumentErrorBuilder()
               << "no code block in the Usage section";
      }
      absl::StrAppend(&page, "# SYNOPSIS\n\n```\n", *synopsis, "\n```\n\n");
      continue;
    }
    ASSIGN_OR_RETURN(std::string text, PageText(section));
    absl::StrAppend(&page, "# ", absl::AsciiStrToUpper(title), "\n\n", text,
                    "\n\n");
  }
  absl::StrAppend(&page, "# SEE ALSO\n\n`mount(8)`, `fuse(4)`\n");
  return page;
}

}  // namespace dcfs
