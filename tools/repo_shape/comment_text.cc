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
  std::vector<Piece> strings;  // without their quotes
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

// Where the string of shell whose quote is at `begin` has its other quote, or
// the end of the text.
size_t ShellStringEnd(std::string_view text, size_t begin) {
  char quote = text[begin];
  size_t at = begin + 1;
  while (at < text.size() && text[at] != quote) {
    at += text[at] == '\\' && quote == '"' ? 2 : 1;
  }
  return std::min(at, text.size());
}

// A `#` that begins a word outside quotes, so not `$#` or `${#x}`.
Pieces ShellPieces(std::string_view text) {
  Pieces pieces;
  size_t at = 0;
  while (at < text.size()) {
    char c = text[at];
    size_t end = at + 1;
    if (c == '\\') {
      end = std::min(at + 2, text.size());
      pieces.strings.push_back({.begin = at, .end = end});
    } else if (c == '\'' || c == '"') {
      end = ShellStringEnd(text, at);
      pieces.strings.push_back({.begin = at + 1, .end = end});
      end = std::min(end + 1, text.size());
    } else if (c == '#' &&
               (at == 0 || absl::StrContains(" \t\n;&|(", text[at - 1]))) {
      end = LineEnd(text, at);
      pieces.comments.push_back({.begin = at, .end = end});
    }
    at = end;
  }
  return pieces;
}

// The quote of the string of Python that starts at `begin`: one or three.
std::string_view PythonQuote(std::string_view text, size_t begin) {
  constexpr size_t kThreeQuotes = 3;
  std::string_view quote = text.substr(begin, kThreeQuotes);
  bool triple = quote == R"(""")" || quote == "'''";
  return triple ? quote : quote.substr(0, 1);
}

// The end of the string of Python whose quote is at `begin`. One that is not
// closed ends with its line, or with the text if it has three quotes.
size_t PythonStringEnd(std::string_view text, size_t begin) {
  std::string_view quote = PythonQuote(text, begin);
  bool triple = quote.size() > 1;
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
      std::string_view quote = PythonQuote(text, at);
      std::string_view held =
          text.substr(at + quote.size(), end - at - quote.size());
      if (held.ends_with(quote)) held.remove_suffix(quote.size());
      pieces.strings.push_back(
          {.begin = at + quote.size(), .end = at + quote.size() + held.size()});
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

std::string CodeOf(std::string_view path, std::string_view text) {
  Language language = LanguageOf(path);
  if (language == Language::kCxx) return CodeText(text);
  Pieces pieces = PiecesOf(language, text);
  return Blanked(Blanked(text, pieces.comments), pieces.strings);
}

}  // namespace dcfs
