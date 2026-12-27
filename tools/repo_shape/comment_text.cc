// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/comment_text.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/repo_shape/markdown_text.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/style/cxx_text.h"

namespace dcfs {
namespace {

enum class Language { kCxx, kShell, kPython, kTla, kOther };

Language LanguageOf(std::string_view path) {
  std::string_view name = BaseName(path);
  if (IsCxxFile(path) || path.ends_with(".c") || path.ends_with(".proto")) {
    return Language::kCxx;
  }
  if (path.ends_with(".sh")) return Language::kShell;
  if (path.ends_with(".py") || path.ends_with(".bzl") || name == "BUILD" ||
      name == "BUILD.bazel") {
    return Language::kPython;
  }
  return path.ends_with(".tla") ? Language::kTla : Language::kOther;
}

// A comment, or a string that stands alone: text[begin, end).
struct Piece {
  size_t begin = 0;
  size_t end = 0;
};

struct Pieces {
  std::vector<Piece> comments;
  std::vector<Piece> docstrings;
};

size_t LineEnd(std::string_view text, size_t from) {
  return std::min(text.find('\n', from), text.size());
}

// Whether the string whose quote is at `at` is the first thing on its line. It
// may have the prefix of a raw string or of a Unicode one.
bool BeginsItsLine(std::string_view text, size_t at) {
  static const absl::NoDestructor<RE2> kBefore(R"((?:^|\n)[ \t]*[rRuU]?$)");
  return RE2::PartialMatch(text.substr(0, at), *kBefore);
}

// A `#` that begins a word outside quotes, so not `$#` or `${#x}`.
Pieces ShellPieces(std::string_view text) {
  Pieces pieces;
  char quote = '\0';
  for (size_t at = 0; at < text.size(); ++at) {
    char c = text[at];
    if (c == '\\' && quote != '\'') {
      ++at;
    } else if (quote != '\0') {
      if (c == quote) quote = '\0';
    } else if (c == '\'' || c == '"') {
      quote = c;
    } else if (c == '#' &&
               (at == 0 || absl::StrContains(" \t\n;&|(", text[at - 1]))) {
      size_t end = LineEnd(text, at);
      pieces.comments.push_back({.begin = at, .end = end});
      at = end - 1;
    }
  }
  return pieces;
}

// The end of the string of Python whose quote is at `begin`. One that is not
// closed ends with its line, or with the text if it has three quotes.
size_t PythonStringEnd(std::string_view text, size_t begin) {
  std::string_view from_quote = text.substr(begin);
  bool triple =
      from_quote.starts_with(R"(""")") || from_quote.starts_with("'''");
  constexpr size_t kThreeQuotes = 3;
  std::string_view quote = from_quote.substr(0, triple ? kThreeQuotes : 1);
  for (size_t at = begin + quote.size(); at < text.size(); ++at) {
    if (text[at] == '\\') {
      ++at;
    } else if (text.substr(at).starts_with(quote)) {
      return at + quote.size();
    } else if (text[at] == '\n' && !triple) {
      return at;
    }
  }
  return text.size();
}

// The docstrings are the strings that begin a line outside every bracket.
Pieces PythonPieces(std::string_view text) {
  Pieces pieces;
  int depth = 0;
  size_t at = 0;
  while (at < text.size()) {
    char c = text[at];
    size_t end = at + 1;
    if (c == '#') {
      end = LineEnd(text, at);
      pieces.comments.push_back({.begin = at, .end = end});
    } else if (c == '"' || c == '\'') {
      end = PythonStringEnd(text, at);
      if (depth == 0 && BeginsItsLine(text, at)) {
        pieces.docstrings.push_back({.begin = at, .end = end});
      }
    } else if (absl::StrContains("([{", c)) {
      ++depth;
    } else if (absl::StrContains(")]}", c)) {
      --depth;
    }
    at = end;
  }
  return pieces;
}

// `\*` to the end of the line, and `(*` to the first `*)`.
Pieces TlaPieces(std::string_view text) {
  static const absl::NoDestructor<RE2> kComment(
      R"(((?s:\(\*.*?\*\))|\\\*[^\n]*))");
  Pieces pieces;
  std::string_view rest = text;
  std::string_view found;
  while (RE2::FindAndConsume(&rest, *kComment, &found)) {
    size_t end = text.size() - rest.size();
    pieces.comments.push_back({.begin = end - found.size(), .end = end});
  }
  return pieces;
}

Pieces PiecesOf(Language language, std::string_view text) {
  if (language == Language::kShell) return ShellPieces(text);
  if (language == Language::kPython) return PythonPieces(text);
  if (language == Language::kTla) return TlaPieces(text);
  return {};
}

// `text` with `pieces` blanked and the newlines kept.
std::string Blanked(std::string_view text, const std::vector<Piece> &pieces) {
  std::string blanked(text);
  for (const Piece &piece : pieces) {
    for (size_t at = piece.begin; at < piece.end; ++at) {
      if (blanked[at] != '\n') blanked[at] = ' ';
    }
  }
  return blanked;
}

// Adds the lines of `piece`, whose first is `number`. `rest` has the lines of
// the file without its comments.
void AddLines(std::string_view piece, int number,
              const std::vector<std::string_view> &rest, CommentLines &lines) {
  for (std::string_view part : absl::StrSplit(piece, '\n')) {
    CommentLine &line = lines[number];
    absl::StrAppend(&line.text, line.text.empty() ? "" : " ", part);
    line.alone =
        absl::StripAsciiWhitespace(rest[static_cast<size_t>(number) - 1])
            .empty();
    ++number;
  }
}

// The lines of `pieces` of `text`.
CommentLines LinesOf(std::string_view text, const std::vector<Piece> &pieces) {
  std::string blanked = Blanked(text, pieces);
  std::vector<std::string_view> rest = absl::StrSplit(blanked, '\n');
  CommentLines lines;
  int number = 1;
  size_t counted = 0;
  for (const Piece &piece : pieces) {
    number += static_cast<int>(
        absl::c_count(text.substr(counted, piece.begin - counted), '\n'));
    counted = piece.begin;
    AddLines(text.substr(piece.begin, piece.end - piece.begin), number, rest,
             lines);
  }
  return lines;
}

CommentLines CxxLines(std::string_view text) {
  std::string blanked = WithoutComments(text);
  std::vector<std::string_view> rest = absl::StrSplit(blanked, '\n');
  CommentLines lines;
  for (const CxxComment &comment : CxxComments(text)) {
    AddLines(comment.text, comment.line, rest, lines);
  }
  return lines;
}

}  // namespace

bool HasKnownComments(std::string_view path) {
  Language language = LanguageOf(path);
  return language != Language::kTla && language != Language::kOther &&
         !path.ends_with(".proto");
}

CommentLines ReadComments(std::string_view path, std::string_view text) {
  Language language = LanguageOf(path);
  if (language == Language::kCxx) return CxxLines(text);
  return LinesOf(text, PiecesOf(language, text).comments);
}

absl::btree_map<int, std::string> ReadProse(std::string_view path,
                                            std::string_view text) {
  absl::btree_map<int, std::string> prose;
  if (path.ends_with(".md")) {
    int number = 0;
    for (const MarkdownLine &line : MarkdownLines(text)) {
      ++number;
      if (!line.fenced) prose[number] = line.text;
    }
    return prose;
  }
  for (const auto &[number, line] : ReadComments(path, text)) {
    prose[number] = line.text;
  }
  if (!path.ends_with(".py")) return prose;
  for (const auto &[number, line] :
       LinesOf(text, PythonPieces(text).docstrings)) {
    prose[number] = line.text;
  }
  return prose;
}

std::string WithoutCommentsOf(std::string_view path, std::string_view text) {
  Language language = LanguageOf(path);
  if (language == Language::kCxx) return WithoutComments(text);
  return Blanked(text, PiecesOf(language, text).comments);
}

}  // namespace dcfs
