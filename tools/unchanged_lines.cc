// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/unchanged_lines.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

// The fields of a row: its kind, a number and a name.
constexpr size_t kRowFields = 3;

std::vector<std::string_view> Lines(std::string_view text) {
  return absl::StrSplit(text, '\n', absl::SkipEmpty());
}

// One hunk of a `git diff -U0`: the lines it removes and the lines it adds
// (the first of them the line `first` of the new file).
struct Hunk {
  std::string file;
  std::vector<std::string> removed;
  std::vector<std::string> added;
  int first = 0;
};

// The line counts and the new start of a hunk header, after its `@@ -`.
struct Header {
  int old_count = 0;
  int new_count = 0;
  int new_start = 0;
};

// The number after `-`/`+` of a hunk header's range (`12,3` or `12`) and its
// count (1 when absent).
bool ParseRange(std::string_view range, int *start, int *count) {
  std::vector<std::string_view> parts = absl::StrSplit(range, ',');
  *count = 1;
  return absl::SimpleAtoi(parts[0], start) &&
         (parts.size() == 1 || absl::SimpleAtoi(parts[1], count));
}

std::optional<Header> ParseHeader(std::string_view line) {
  std::vector<std::string_view> ranges =
      absl::StrSplit(line, ' ', absl::SkipEmpty());
  Header header;
  int old_start = 0;
  if (ranges.size() < 2 ||
      !ParseRange(ranges[0], &old_start, &header.old_count) ||
      !absl::ConsumePrefix(&ranges[1], "+") ||
      !ParseRange(ranges[1], &header.new_start, &header.new_count)) {
    return std::nullopt;
  }
  return header;
}

// Takes `line`, in the body of `hunk` with `header` lines left, if it is one
// of them. A `\ No newline` line is none.
void TakeLine(std::string_view line, Hunk &hunk, Header &left) {
  if (absl::ConsumePrefix(&line, "+")) {
    hunk.added.emplace_back(line);
    --left.new_count;
  } else if (absl::ConsumePrefix(&line, "-")) {
    hunk.removed.emplace_back(line);
    --left.old_count;
  }
}

// The hunks of `diff` (a `git diff -U0`), and an empty one for each file that
// moved; those of a deleted file have no file name. A line is told from a file
// header by the counts of the hunk it is in, as git's own readers do.
std::vector<Hunk> Hunks(std::string_view diff) {
  std::vector<Hunk> hunks;
  std::string file;
  Header left;
  for (std::string_view line : Lines(diff)) {
    if (left.old_count > 0 || left.new_count > 0) {
      TakeLine(line, hunks.back(), left);
    } else if (absl::ConsumePrefix(&line, "+++ ")) {
      line = line.substr(0, line.find('\t'));
      absl::ConsumePrefix(&line, "b/");
      file = line == "/dev/null" ? "" : std::string(line);
    } else if (absl::ConsumePrefix(&line, "rename to ")) {
      // A file that only moved has no hunk of its own: this one has no line.
      Hunk moved;
      moved.file = std::string(line);
      hunks.push_back(std::move(moved));
    } else if (absl::ConsumePrefix(&line, "@@ -")) {
      std::optional<Header> header = ParseHeader(line);
      if (!header) continue;
      left = *header;
      Hunk hunk;
      hunk.file = file;
      hunk.first = header->new_start;
      hunks.push_back(std::move(hunk));
    }
  }
  return hunks;
}

bool IsIdentifierChar(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// Words that may stand before a `::` that starts a qualified name.
constexpr auto kKeywords = std::to_array<std::string_view>(
    {"return", "throw", "new", "co_return", "co_yield", "co_await", "case"});

// Whether `token` is a name: an identifier that is no keyword.
bool IsName(std::string_view token) {
  return !absl::ascii_isdigit(static_cast<unsigned char>(token[0])) &&
         IsIdentifierChar(token[0]) && !absl::c_linear_search(kKeywords, token);
}

// The end of the word, number or literal that starts at `at` in `line`.
size_t SkipToken(std::string_view line, size_t at) {
  char c = line[at];
  if (IsIdentifierChar(c)) {
    // A digit separator (`1'000`) is no literal.
    while (at < line.size() && (IsIdentifierChar(line[at]) ||
                                (line[at] == '\'' && at + 1 < line.size() &&
                                 IsIdentifierChar(line[at + 1])))) {
      ++at;
    }
    return at;
  }
  if (c == '"' || c == '\'') {
    for (++at; at < line.size() && line[at] != c; ++at) {
      if (line[at] == '\\') ++at;
    }
    return std::min(at + 1, line.size());
  }
  return at + (absl::StartsWith(line.substr(at), "::") ? 2 : 1);
}

// The tokens of a line of C++: words and numbers, string and character
// literals, `::` and every other character on its own; no white space and no
// comment (a `//` one runs to the end of the line).
std::vector<std::string> Tokens(std::string_view line) {
  std::vector<std::string> tokens;
  for (size_t at = 0; at < line.size();) {
    if (absl::StartsWith(line.substr(at), "//")) break;
    if (absl::ascii_isspace(static_cast<unsigned char>(line[at]))) {
      ++at;
      continue;
    }
    size_t end = SkipToken(line, at);
    tokens.emplace_back(line.substr(at, end - at));
    at = end;
  }
  return tokens;
}

using TokenList = std::vector<std::string>;

constexpr auto kScope = std::to_array<std::string_view>({"::"});
constexpr auto kDcfsScope = std::to_array<std::string_view>({"dcfs", "::"});
constexpr auto kNamespaceDcfs =
    std::to_array<std::string_view>({"namespace", "dcfs", "::"});

// Whether `tokens` end with `suffix`.
bool EndsWith(const TokenList &tokens,
              std::span<const std::string_view> suffix) {
  return tokens.size() >= suffix.size() &&
         absl::c_equal(suffix, std::span(tokens).last(suffix.size()));
}

// Whether a `Q` that follows `out` is no member of another namespace: it
// follows nothing, or `dcfs::` (itself unqualified or global: `::dcfs::`).
bool IsDcfsRelative(const TokenList &out) {
  if (!EndsWith(out, kScope)) return true;
  if (!EndsWith(out, kDcfsScope)) return false;
  std::span<const std::string> before =
      std::span(out).first(out.size() - kDcfsScope.size());
  if (before.empty() || before.back() != "::") return true;
  before = before.first(before.size() - 1);
  return before.empty() || !IsName(before.back());
}

// Deletes `dcfs::` (and a global `::` before it) from the end of `out`.
void DropDcfs(TokenList &out) {
  if (!EndsWith(out, kDcfsScope)) return;
  out.resize(out.size() - kDcfsScope.size());
  if (EndsWith(out, kScope)) out.pop_back();
}

// `tokens` with `Q::` deleted for each Q of `retired`, where Q is no member
// of another namespace; with `dcfs_too`, `dcfs::Q::` and `::dcfs::Q::`
// whole. The declaration `namespace dcfs::Q {` becomes `namespace dcfs {`.
TokenList Without(const TokenList &tokens, const TokenList &retired,
                  bool dcfs_too) {
  TokenList out;
  for (size_t i = 0; i < tokens.size(); ++i) {
    if (!absl::c_linear_search(retired, tokens[i]) || !IsDcfsRelative(out)) {
      out.push_back(tokens[i]);
      continue;
    }
    std::string_view next;
    if (i + 1 < tokens.size()) next = tokens[i + 1];
    if (next == "::") {
      ++i;
      if (dcfs_too) DropDcfs(out);
    } else if ((next.empty() || next == "{") && EndsWith(out, kNamespaceDcfs)) {
      out.pop_back();
    } else {
      out.push_back(tokens[i]);
    }
  }
  return out;
}

TokenList TokensOf(const std::vector<std::string> &lines) {
  TokenList all;
  for (const std::string &line : lines) {
    for (std::string &token : Tokens(line)) {
      all.push_back(std::move(token));
    }
  }
  return all;
}

// The ways a run of tokens may read: as it is, with `Q::` deleted, with
// `dcfs::Q::` deleted.
using Readings = std::vector<TokenList>;

Readings ReadingsOf(const TokenList &tokens, const TokenList &retired) {
  return {tokens, Without(tokens, retired, false),
          Without(tokens, retired, true)};
}

// The numbers of the added lines of `hunk` that change no behaviour: all of
// them when the hunk only reflows its tokens, else, when it adds as many lines
// as it removes, those that read as the removed line in the same place (a
// line that moves past another is a change), and the lines with no token.
std::vector<int> UnchangedNumbers(const Hunk &hunk, const TokenList &retired) {
  bool reflow = absl::c_linear_search(
      ReadingsOf(TokensOf(hunk.removed), retired), TokensOf(hunk.added));
  bool paired = hunk.removed.size() == hunk.added.size();
  std::vector<int> numbers;
  for (size_t i = 0; i < hunk.added.size(); ++i) {
    TokenList tokens = Tokens(hunk.added[i]);
    bool same =
        reflow || tokens.empty() ||
        (paired && absl::c_linear_search(
                       ReadingsOf(Tokens(hunk.removed[i]), retired), tokens));
    if (same) numbers.push_back(hunk.first + static_cast<int>(i));
  }
  return numbers;
}

// Whether the name at `at` of `text` is no member of another scope: nothing,
// a character that is no part of a name, or the `::` of the global scope
// (itself after no name) precedes it.
bool StartsScope(const std::string &text, size_t at) {
  std::string_view before = std::string_view(text).substr(0, at);
  if (before.empty()) return true;
  if (IsIdentifierChar(before.back())) return false;
  if (before.back() != ':') return true;
  if (!absl::ConsumeSuffix(&before, "::")) return false;
  return before.empty() ||
         (!IsIdentifierChar(before.back()) && before.back() != ':');
}

constexpr std::string_view kDcfsText = "dcfs::";

// `text` without each `Q::` that starts a scope (`mytestonly::` and
// `absl::testonly::` stay), or that follows a `dcfs::` that does. Text inside a
// literal is still deleted from: this reads the text of a line, not its tokens.
std::string DeleteQualifier(std::string text, const std::string &name) {
  std::string needle = absl::StrCat(name, "::");
  for (size_t at = text.find(needle); at != std::string::npos;
       at = text.find(needle, at)) {
    bool after_dcfs =
        at >= kDcfsText.size() &&
        std::string_view(text).substr(at - kDcfsText.size(),
                                      kDcfsText.size()) == kDcfsText &&
        StartsScope(text, at - kDcfsText.size());
    if (StartsScope(text, at) || after_dcfs) {
      text.erase(at, needle.size());
    } else {
      at += needle.size();
    }
  }
  return text;
}

// `text` without each `dcfs::Q::` that starts a scope, and the global `::`
// before it.
std::string DeleteDcfsQualifier(std::string text, const std::string &name) {
  std::string needle = absl::StrCat(kDcfsText, name, "::");
  for (size_t at = text.find(needle); at != std::string::npos;
       at = text.find(needle, at)) {
    if (!StartsScope(text, at)) {
      at += needle.size();
      continue;
    }
    size_t from = at > 0 && text[at - 1] == ':' ? at - 2 : at;
    text.erase(from, needle.size() + (at - from));
    at = from;
  }
  return text;
}

// `line` with each `Q::` of `retired` deleted, as text, and with `dcfs::Q::`.
std::vector<std::string> ExactReadings(const std::string &line,
                                       const TokenList &retired) {
  std::vector<std::string> readings = {line, line, line};
  for (const std::string &name : retired) {
    readings[1] = DeleteQualifier(readings[1], name);
    readings[2] = DeleteDcfsQualifier(readings[2], name);
  }
  return readings;
}

// The numbers of the added lines of `hunk` of a file that holds a raw string,
// in which white space and `//` are text: those that equal, in place, the
// removed line of a hunk that adds as many lines as it removes, exactly or
// once `Q::` is deleted from it as text.
std::vector<int> UnchangedExact(const Hunk &hunk, const TokenList &retired) {
  std::vector<int> numbers;
  if (hunk.removed.size() != hunk.added.size()) return numbers;
  for (size_t i = 0; i < hunk.added.size(); ++i) {
    if (absl::c_linear_search(ExactReadings(hunk.removed[i], retired),
                              hunk.added[i])) {
      numbers.push_back(hunk.first + static_cast<int>(i));
    }
  }
  return numbers;
}

// Whether `text`, what follows a directive, is `NAME` alone, or in a comment
// if `commented`, for the NAME of a header guard.
bool IsGuardName(std::string_view text, bool commented) {
  text = absl::StripAsciiWhitespace(text);
  if (commented && !absl::ConsumePrefix(&text, "// ")) return false;
  return absl::EndsWith(text, "_H_") && absl::c_all_of(text, IsIdentifierChar);
}

// Whether `line` is an #include of a header or a line of a header guard. They
// stand outside every function, so no coverage run counts them. Another
// directive may choose what is compiled, and an included file that is no
// header (`table.inc`) may be code of the place it is included at.
bool HoldsNoCode(std::string_view line) {
  if (absl::ConsumePrefix(&line, "#ifndef ") ||
      absl::ConsumePrefix(&line, "#define ")) {
    return IsGuardName(line, /*commented=*/false);
  }
  if (absl::ConsumePrefix(&line, "#endif ")) {
    return IsGuardName(line, /*commented=*/true);
  }
  if (!absl::ConsumePrefix(&line, "#include ")) return false;
  bool quoted = absl::StartsWith(line, "\"");
  if (!quoted && !absl::StartsWith(line, "<")) return false;
  size_t end = line.find(quoted ? '"' : '>', 1);
  if (end == std::string_view::npos) return false;
  // `<vector>` is a header too.
  std::string_view name = line.substr(1, end - 1);
  if (!absl::EndsWith(name, ".h") && (quoted || absl::StrContains(name, '.'))) {
    return false;
  }
  std::string_view rest = absl::StripAsciiWhitespace(line.substr(end + 1));
  return rest.empty() || absl::StartsWith(rest, "//");
}

// The namespace a line declares (`namespace Q {` or `namespace dcfs::Q {`),
// if it does.
std::optional<std::string> Declared(std::string_view line) {
  line = absl::StripAsciiWhitespace(line);
  if (!absl::ConsumePrefix(&line, "namespace ")) return std::nullopt;
  absl::ConsumePrefix(&line, "dcfs::");
  size_t length = 0;
  while (length < line.size() && IsIdentifierChar(line[length])) ++length;
  std::string name(line.substr(0, length));
  line = absl::StripAsciiWhitespace(line.substr(length));
  if (name.empty() || name == "dcfs" || (!line.empty() && line[0] != '{')) {
    return std::nullopt;
  }
  return name;
}

}  // namespace

std::vector<std::string> RemovedNamespaces(std::string_view diff) {
  std::vector<std::string> removed;
  std::vector<std::string> added;
  for (const Hunk &hunk : Hunks(diff)) {
    for (const std::string &line : hunk.removed) {
      if (std::optional<std::string> name = Declared(line)) {
        removed.push_back(*name);
      }
    }
    for (const std::string &line : hunk.added) {
      if (std::optional<std::string> name = Declared(line)) {
        added.push_back(*name);
      }
    }
  }
  std::erase_if(removed, [&](const std::string &name) {
    return absl::c_linear_search(added, name);
  });
  absl::c_sort(removed);
  removed.erase(std::ranges::unique(removed).begin(), removed.end());
  return removed;
}

absl::btree_map<std::string, AddedLines> AddedLinesOf(
    std::string_view diff, const std::vector<std::string> &retired,
    const absl::btree_map<std::string, int> &raw_strings) {
  absl::btree_map<std::string, AddedLines> files;
  for (const Hunk &hunk : Hunks(diff)) {
    if (hunk.file.empty()) continue;
    AddedLines &lines = files[hunk.file];
    lines.added += static_cast<int>(hunk.added.size());
    auto raw = raw_strings.find(hunk.file);
    bool exact = raw != raw_strings.end();
    std::vector<int> same =
        exact ? UnchangedExact(hunk, retired) : UnchangedNumbers(hunk, retired);
    for (size_t i = 0; i < hunk.added.size(); ++i) {
      int number = hunk.first + static_cast<int>(i);
      if (absl::c_linear_search(same, number) ||
          ((!exact || number < raw->second) && HoldsNoCode(hunk.added[i]))) {
        lines.unchanged.push_back(number);
      }
    }
  }
  return files;
}

std::string FormatUnchangedRows(
    const absl::btree_map<std::string, AddedLines> &files) {
  std::string rows;
  for (const auto &[name, lines] : files) {
    absl::StrAppend(&rows, "file ", lines.added, " ", name, "\n");
    for (int number : lines.unchanged) {
      absl::StrAppend(&rows, "unchanged ", number, " ", name, "\n");
    }
  }
  return rows;
}

absl::btree_map<std::string, AddedLines> ParseUnchangedRows(
    std::string_view rows) {
  absl::btree_map<std::string, AddedLines> files;
  for (std::string_view row : Lines(rows)) {
    std::vector<std::string_view> parts =
        absl::StrSplit(row, absl::MaxSplits(' ', kRowFields - 1));
    int number = 0;
    if (parts.size() != kRowFields || !absl::SimpleAtoi(parts[1], &number)) {
      continue;
    }
    if (parts[0] == "file") {
      files[std::string(parts[2])].added = number;
    } else if (parts[0] == "unchanged") {
      files[std::string(parts[2])].unchanged.push_back(number);
    }
  }
  return files;
}

}  // namespace dcfs
