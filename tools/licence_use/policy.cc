// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/licence_use/policy.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "groundrules/refusal.h"
#include "tools/licence_use/notice.h"

namespace dcfs {
namespace {

constexpr Rule kRule("docs/rules/licenses/lgpl-header-layouts.md");

Refusal UnreadableRow() {
  return {Phrase("a row of header_uses cannot be read"),
          Phrase("make header_uses.cc and policy.cc agree"), kRule};
}

// The fields of an `includes`, a `uses` and a `defines` row (header_uses.h).
constexpr size_t kIncludesFields = 4;
constexpr size_t kUsesFields = 6;
constexpr size_t kDefinesFields = 4;

// The rows of `rows` that begin with `what`, in fields; nothing for a row that
// has not `kFields` of them.
template <size_t kFields>
std::vector<std::optional<std::array<std::string_view, kFields>>> RowsOf(
    std::string_view what, std::string_view rows) {
  std::vector<std::optional<std::array<std::string_view, kFields>>> found;
  for (std::string_view row : absl::StrSplit(rows, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> words = absl::StrSplit(row, " | ");
    if (words.front() != what) continue;
    std::array<std::string_view, kFields> fields;
    if (words.size() == kFields) {
      absl::c_copy(words, fields.begin());
      found.emplace_back(fields);
    } else {
      found.push_back(std::nullopt);
    }
  }
  return found;
}

bool IsInWord(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// The place in `text` after the next `end` from `from` on.
size_t After(std::string_view end, std::string_view text, size_t from) {
  size_t found = text.find(end, from);
  return found == std::string_view::npos ? text.size() : found + end.size();
}

// The end of the string literal whose quote is at `quote`.
size_t EndOfLiteral(std::string_view text, size_t quote) {
  size_t at = quote + 1;
  while (at < text.size() && text[at] != '"' && text[at] != '\n') {
    at += text[at] == '\\' ? 2 : 1;
  }
  return std::min(at + 1, text.size());
}

// The end of the comment, literal, identifier or single character at `at`.
size_t EndOfPiece(std::string_view text, size_t at) {
  std::string_view rest = text.substr(at);
  if (absl::StartsWith(rest, "//")) return After("\n", text, at);
  if (absl::StartsWith(rest, "/*")) return After("*/", text, at + 2);
  if (rest.front() == '"') return EndOfLiteral(text, at);
  if (!IsInWord(rest.front())) return at + 1;
  while (at < text.size() && IsInWord(text[at])) ++at;
  return at;
}

// `text` cut into identifiers and single characters, without white space,
// comments and literals.
std::vector<std::string_view> Tokens(std::string_view text) {
  std::vector<std::string_view> tokens;
  size_t end = 0;
  for (size_t at = 0; at < text.size(); at = end) {
    end = EndOfPiece(text, at);
    std::string_view piece = text.substr(at, end - at);
    if (absl::StartsWith(piece, "//") || absl::StartsWith(piece, "/*") ||
        piece.front() == '"' ||
        absl::ascii_isspace(static_cast<unsigned char>(piece.front()))) {
      continue;
    }
    tokens.push_back(piece);
  }
  return tokens;
}

// Whether `tokens`, from the `(` at `open`, is a parameter list with a body
// after it.
bool IsFunctionBodyAfter(const std::vector<std::string_view> &tokens,
                         size_t open) {
  size_t depth = 0;
  for (size_t i = open; i < tokens.size(); ++i) {
    if (tokens[i] == "(") ++depth;
    if (tokens[i] == ")" && --depth == 0) {
      return i + 1 < tokens.size() && tokens[i + 1] == "{";
    }
  }
  return false;
}

// Whether the name at `at` is that of a macro, a structure or a function that
// is defined there.
bool IsDefinition(const std::vector<std::string_view> &tokens, size_t at) {
  std::string_view before = at == 0 ? "" : tokens[at - 1];
  std::string_view after = at + 1 == tokens.size() ? "" : tokens[at + 1];
  if (before == "define") return at >= 2 && tokens[at - 2] == "#";
  if (after == "{") return before == "struct" || before == "union";
  return after == "(" && IsFunctionBodyAfter(tokens, at + 1);
}

// The call `RULE(` of a module file that has `name = "NAME"`, up to the `)`
// at the beginning of a line, where buildifier puts it.
std::optional<std::string_view> CallNamed(std::string_view module_bazel,
                                          std::string_view name) {
  size_t at = module_bazel.find(absl::StrCat("\n    name = \"", name, "\",\n"));
  if (at == std::string_view::npos) return std::nullopt;
  std::string_view rest = module_bazel.substr(at + 1);
  return rest.substr(0, rest.find("\n)"));
}

// The repository of a path from the runfiles' root, empty for this one.
std::string_view RepositoryOf(std::string_view path) {
  if (!absl::ConsumePrefix(&path, "../")) return "";
  return path.substr(0, path.find('/'));
}

bool IsHeader(std::string_view path) {
  return absl::EndsWith(path, ".h") || absl::EndsWith(path, ".hpp") ||
         absl::EndsWith(path, ".inc");
}

// Section 5: "small macros and small inline functions (ten lines or less in
// length)". Every line of the definition is counted.
constexpr int kSmall = 10;

// Why the paragraph does not leave a use free, or "" if it does.
std::string WhyNotFree(std::string_view kind, int lines) {
  if (kind == "struct" || kind == "enum" || kind == "type" ||
      kind == "number") {
    return "";
  }
  if (kind != "macro" && kind != "function") {
    return "is no layout, number, macro or function";
  }
  if (lines == 0) {
    return "is only declared there, so that the library would be linked";
  }
  return lines > kSmall ? absl::StrCat("has ", lines, " lines") : "";
}

}  // namespace

std::vector<Refusal> CheckHeaderUses(std::string_view rows) {
  std::vector<Refusal> refusals;
  for (const auto &row : RowsOf<kIncludesFields>("includes", rows)) {
    if (!row.has_value()) {
      refusals.push_back(UnreadableRow());
      continue;
    }
    const auto &[what, licence, header, file] = *row;
    if (licence == "lgpl") continue;
    refusals.emplace_back(
        Phrase("the source ", file, " includes ", header,
               ", which is under the GPL"),
        Phrase("do without it: the GPL leaves no use of a header free"), kRule);
  }
  for (const auto &row : RowsOf<kUsesFields>("uses", rows)) {
    int lines = 0;
    if (!row.has_value()) {
      refusals.push_back(UnreadableRow());
      continue;
    }
    const auto &[what, header, kind, name, length, file] = *row;
    if (!absl::SimpleAtoi(length, &lines)) {
      refusals.push_back(UnreadableRow());
      continue;
    }
    std::string why = WhyNotFree(kind, lines);
    if (why.empty()) continue;
    refusals.emplace_back(
        Phrase("the source ", file, " uses the ", kind, " ", name, " of ",
               header, ", which is under the LGPL and ", why),
        Phrase("use the header's layouts, its numbers and its macros and "
               "inline functions of ten lines or less"),
        kRule);
  }
  for (const auto &row : RowsOf<kDefinesFields>("defines", rows)) {
    if (!row.has_value()) refusals.push_back(UnreadableRow());
  }
  return refusals;
}

std::vector<Refusal> CheckNotices(std::span<const SourceText> sources) {
  absl::btree_set<std::string_view> compiled;
  for (const SourceText &source : sources) {
    if (!IsHeader(source.path)) compiled.insert(RepositoryOf(source.path));
  }
  std::vector<Refusal> refusals;
  for (const SourceText &source : sources) {
    Notice notice = NoticeAtTop(source.text);
    if (notice == Notice::kOther) continue;
    if (notice == Notice::kGpl) {
      refusals.emplace_back(Phrase("the source ", source.path,
                                   " of a shipped binary is under the GPL"),
                            Phrase("drop the dependency"), kRule);
    } else if (!IsHeader(source.path) ||
               compiled.contains(RepositoryOf(source.path))) {
      refusals.emplace_back(
          Phrase("the source ", source.path,
                 " is under the LGPL and its "
                 "repository is linked into a shipped binary"),
          Phrase("depend on a target that holds the header alone"), kRule);
    }
  }
  return refusals;
}

absl::btree_set<std::string> LgplArchives(std::string_view rows) {
  constexpr std::string_view kArchive = "+http_archive+";
  absl::btree_set<std::string> archives;
  for (const auto &row : RowsOf<kIncludesFields>("includes", rows)) {
    if (!row.has_value()) continue;
    const auto &[what, licence, header, file] = *row;
    size_t at = header.find(kArchive);
    if (licence != "lgpl" || at == std::string_view::npos) continue;
    std::string_view name = header.substr(at + kArchive.size());
    archives.emplace(name.substr(0, name.find('/')));
  }
  return archives;
}

std::vector<Refusal> CheckUnpatched(std::string_view archive,
                                    std::string_view module_bazel) {
  std::vector<Refusal> refusals;
  std::optional<std::string_view> call = CallNamed(module_bazel, archive);
  if (!call.has_value()) {
    refusals.emplace_back(
        Phrase("no archive `", archive, "` is found in MODULE.bazel"),
        Phrase("read it where it is now fetched"), kRule);
    return refusals;
  }
  for (std::string_view line : absl::StrSplit(*call, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!absl::StartsWith(line, "patch") &&
        !absl::StartsWith(line, "remote_patch")) {
      continue;
    }
    refusals.emplace_back(
        Phrase("the archive ", archive, " is changed by `", line, "`"),
        Phrase("use it as published: a published change to it is a work based "
               "on the library, which has to be under the LGPL"),
        kRule);
  }
  return refusals;
}

std::vector<Refusal> CheckNoCopies(std::string_view rows,
                                   const SourceText &source) {
  // The header that defines each name.
  absl::btree_map<std::string_view, std::string_view> headers;
  for (const auto &row : RowsOf<kDefinesFields>("defines", rows)) {
    if (!row.has_value()) continue;
    const auto &[what, header, kind, name] = *row;
    headers.emplace(name, header);
  }
  absl::btree_set<std::string_view> copied;
  std::vector<std::string_view> tokens = Tokens(source.text);
  for (size_t i = 0; i < tokens.size(); ++i) {
    if (headers.contains(tokens[i]) && IsDefinition(tokens, i)) {
      copied.insert(tokens[i]);
    }
  }
  std::vector<Refusal> refusals;
  for (std::string_view name : copied) {
    refusals.emplace_back(
        Phrase("the file ", source.path, " defines ", name, ", which ",
               headers.at(name), " defines under the LGPL"),
        Phrase("include the header: a copy of a portion of it has to be under "
               "its licence"),
        kRule);
  }
  return refusals;
}

}  // namespace dcfs
