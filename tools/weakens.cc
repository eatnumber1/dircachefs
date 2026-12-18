// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/status.h"
#include "tools/command_runner.h"
#include "tools/weakens_build.h"
#include "tools/weakens_input_keys.h"
#include "tools/weakens_lists.h"
#include "tools/weakens_skips.h"

namespace dcfs {
namespace {

// The output of a command that has to succeed, without the final newline.
absl::StatusOr<std::string> Capture(CommandRunner &runner,
                                    std::vector<std::string> argv) {
  std::string line = absl::StrJoin(argv, " ");
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  if (result.exit_code != 0) {
    return InternalErrorBuilder() << "`" << line << "` exit "
                                  << result.exit_code << ": " << result.output;
  }
  return std::string(absl::StripTrailingAsciiWhitespace(result.output));
}

// Whether `output`, git's answer to `git show REVISION:PATH` with exit 128,
// says only that the file is not there (git 2.43's own words, so a localized
// git gives no verdict instead): the path is not in the revision, or the
// revision is the parent of a root commit.
bool IsAbsentFile(std::string_view output, std::string_view revision,
                  std::string_view path) {
  std::string in_revision = absl::StrCat(" in '", revision, "'");
  return absl::StrContains(
             output, absl::StrCat("fatal: path '", path, "' does not exist",
                                  in_revision)) ||
         absl::StrContains(
             output, absl::StrCat("fatal: path '", path,
                                  "' exists on disk, but not", in_revision)) ||
         (revision.ends_with('^') &&
          absl::StrContains(output, absl::StrCat("fatal: invalid object name '",
                                                 revision, "'.")));
}

// The file `path` at `revision`: empty when it is not there (a root
// commit's parent, a file the commit adds or deletes). Any other failure of
// git is an error: the check cannot be made.
absl::StatusOr<std::string> FileAt(CommandRunner &runner,
                                   std::string_view revision,
                                   std::string_view path) {
  constexpr int kFatal = 128;  // git's exit code for a fatal error
  std::vector<std::string> argv = {"git", "show",
                                   absl::StrCat(revision, ":", path)};
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  if (result.exit_code == 0) return std::move(result.output);
  if (result.exit_code == kFatal &&
      IsAbsentFile(result.output, revision, path)) {
    return std::string();
  }
  return InternalErrorBuilder() << "`" << absl::StrJoin(argv, " ") << "` exit "
                                << result.exit_code << ": " << result.output;
}

// The gtest prefixes that declare a test case: the paren in the prefix keeps
// TYPED_TEST_SUITE and TESTS out.
constexpr std::array<std::string_view, 4> kGtestPrefixes = {
    "TEST_F(", "TEST_P(", "TYPED_TEST(", "TEST("};

// The identifier at the start of `line`, consumed from it.
std::string ConsumeName(std::string_view &line) {
  size_t at = 0;
  while (at < line.size() &&
         (absl::ascii_isalnum(static_cast<unsigned char>(line[at])) ||
          line[at] == '_')) {
    ++at;
  }
  std::string name(line.substr(0, at));
  line.remove_prefix(at);
  return name;
}

// The `start[,count]` side of a hunk header: the count is one when omitted.
bool ParseSide(std::string_view side, int &start, int &count) {
  count = 1;
  size_t comma = side.find(',');
  if (!absl::SimpleAtoi(
          comma == std::string_view::npos ? side : side.substr(0, comma),
          &start)) {
    return false;
  }
  return comma == std::string_view::npos ||
         absl::SimpleAtoi(side.substr(comma + 1), &count);
}

// The length of the `@@ ` that opens every git hunk header: the two `@` and
// the space (git's diff format).
constexpr size_t kHunkPrefix = 3;

// A hunk header `@@ -old[,count] +new[,count] @@`, read to the second @@.
std::optional<DiffHunk> ParseHunkHeader(std::string_view line) {
  size_t space = line.find(' ', kHunkPrefix);
  if (space == std::string_view::npos) return std::nullopt;
  std::string_view old_side = line.substr(kHunkPrefix, space - kHunkPrefix);
  std::string_view new_side = line.substr(space + 1);
  if (!absl::ConsumePrefix(&new_side, "+")) return std::nullopt;
  if (size_t tail = new_side.find(" @@"); tail != std::string_view::npos) {
    new_side = new_side.substr(0, tail);
  }
  DiffHunk hunk;
  if (!absl::ConsumePrefix(&old_side, "-") ||
      !ParseSide(old_side, hunk.old_start, hunk.old_count) ||
      !ParseSide(new_side, hunk.new_start, hunk.new_count)) {
    return std::nullopt;
  }
  return hunk;
}

// Whether `path` is a BUILD file, where a removed macro call removes a test.
bool IsBuildFile(std::string_view path) {
  std::string_view base = path.substr(path.rfind('/') + 1);
  return base == "BUILD.bazel";
}

// Whether the path has `directory` as one of its directories.
bool HasDirectory(std::string_view path, std::string_view directory) {
  return absl::StrContains(absl::StrCat("/", path),
                           absl::StrCat("/", directory, "/"));
}

// The files whose changed strings and removed cases the weakens check reads:
// test sources (`*_test.{cc,py,sh,bzl}`), BUILD files, the fixtures of the
// style matchers, the model checker's configurations and known-bug and
// limitation specs, and everything under test/, testdata/ and testonly/. A
// reworded string in production code is no changed expectation.
bool IsTestFile(std::string_view path) {
  static constexpr std::array<std::string_view, 4> kTestSuffixes = {
      "_test.cc", "_test.py", "_test.sh", "_test.bzl"};
  static constexpr std::array<std::string_view, 2> kDirectories = {"testdata",
                                                                   "testonly"};
  static constexpr std::array<std::string_view, 3> kTrees = {
      "test/", "formal/known_bugs/", "formal/limitations/"};
  static constexpr std::string_view kFixtureTree = "tools/style_matchers/";
  return IsBuildFile(path) ||
         absl::c_any_of(
             kTestSuffixes,
             [&](std::string_view suffix) { return path.ends_with(suffix); }) ||
         (path.starts_with("formal/MC_") && path.ends_with(".cfg")) ||
         (path.starts_with(kFixtureTree) && path.ends_with(".cc")) ||
         absl::c_any_of(kDirectories,
                        [&](std::string_view directory) {
                          return HasDirectory(path, directory);
                        }) ||
         absl::c_any_of(kTrees, [&](std::string_view tree) {
           return path.starts_with(tree);
         });
}

// The lines of the Starlark call that starts at `lines[i]`: the contiguous
// run of the same marker, to the line that closes the call's parens.
std::vector<std::string> CallLines(const std::vector<DiffHunkLine> &lines,
                                   size_t i) {
  std::vector<std::string> call;
  int depth = 0;
  for (size_t at = i; at < lines.size(); ++at) {
    const DiffHunkLine &line = lines[at];
    if (line.marker != lines[i].marker) break;
    call.push_back(line.text);
    for (char c : line.text) {
      if (c == '(') ++depth;
      if (c == ')') --depth;
    }
    if (depth <= 0) break;
  }
  return call;
}

// The test identity `lines[i]` declares, or none: the gtest, Python and shell
// declarations anywhere, and a Starlark test macro call in a BUILD file, whose
// identity is its name attribute or its macro's name.
std::optional<std::string> IdentityOf(std::string_view path,
                                      const std::vector<DiffHunkLine> &lines,
                                      size_t i) {
  std::string_view text = lines[i].text;
  if (std::optional<std::string> identity = GtestCase(text)) {
    return identity;
  }
  if (std::optional<std::string> identity = PythonTest(text)) {
    return identity;
  }
  if (std::optional<std::string> identity = ShellTest(text)) {
    return identity;
  }
  if (IsBuildFile(path)) {
    if (std::optional<std::string> macro = StarlarkTest(text)) {
      std::vector<std::string> call = CallLines(lines, i);
      if (std::optional<std::string> name = NameAttribute(call)) {
        return name;
      }
      return macro;
    }
  }
  return std::nullopt;
}

// Whether the quote at `text[i]` opens a C++ raw string literal: an R right
// before it, alone or after an encoding prefix (u8, u, U or L), that is not
// the end of a longer name.
bool IsRawQuote(std::string_view text, size_t i) {
  if (i == 0 || text[i - 1] != 'R') return false;
  std::string_view before = text.substr(0, i - 1);
  return absl::c_any_of(
      std::initializer_list<std::string_view>{"u8", "u", "U", "L", ""},
      [before](std::string_view prefix) {
        if (!absl::EndsWith(before, prefix)) return false;
        std::string_view rest = before.substr(0, before.size() - prefix.size());
        if (rest.empty()) return true;
        char c = rest.back();
        return !absl::ascii_isalnum(static_cast<unsigned char>(c)) && c != '_';
      });
}

// The delimiter of the raw string literal whose opening quote is `text[i]`
// (R"delim(...)delim": at most 16 characters, none a space, a parenthesis or
// a backslash; C++23 [lex.string]), or none when `text[i]` does not open one.
std::optional<std::string_view> RawDelimiter(std::string_view text, size_t i) {
  constexpr size_t kMaxDelimiter = 16;
  if (text[i] != '"' || !IsRawQuote(text, i)) return std::nullopt;
  size_t open = text.find('(', i + 1);
  if (open == std::string_view::npos || open - i - 1 > kMaxDelimiter) {
    return std::nullopt;
  }
  std::string_view delimiter = text.substr(i + 1, open - i - 1);
  if (delimiter.find_first_of(" )\\\t\v\f\n") != std::string_view::npos) {
    return std::nullopt;
  }
  return delimiter;
}

// A literal that may span lines: what closes it, and where its body starts.
struct LongLiteral {
  std::string closer;
  size_t body = 0;
};

// The literal that may span lines whose opening quote is `text[i]`: a C++ raw
// string literal (closed by )delim") or a Python triple-quoted string (closed
// by the same three quotes), or none.
std::optional<LongLiteral> LongLiteralAt(std::string_view text, size_t i) {
  if (std::optional<std::string_view> delimiter = RawDelimiter(text, i)) {
    return LongLiteral{.closer = absl::StrCat(")", *delimiter, "\""),
                       .body = i + delimiter->size() + 2};
  }
  for (std::string_view quotes : {R"(""")", "'''"}) {
    if (text.substr(i).starts_with(quotes)) {
      return LongLiteral{.closer = std::string(quotes),
                         .body = i + quotes.size()};
    }
  }
  return std::nullopt;
}

// The end of the string or char literal that starts at `text[i]`: the closing
// quote (a backslash escapes the next character; a LongLiteralAt runs to its
// closer), or the end of the text when the literal is not closed.
size_t LiteralEnd(std::string_view text, size_t i) {
  if (std::optional<LongLiteral> literal = LongLiteralAt(text, i)) {
    size_t close = text.find(literal->closer, literal->body);
    return close == std::string_view::npos ? text.size()
                                           : close + literal->closer.size();
  }
  size_t j = i + 1;
  while (j < text.size()) {
    if (text[j] == '\\') {
      j += 2;
      continue;
    }
    if (text[j] == text[i]) break;
    ++j;
  }
  return j < text.size() ? j + 1 : text.size();
}

// The end of the LongLiteralAt a line starts inside, `closer` being what
// closes it (empty: the line starts outside any): past its closer, or the end
// of the line when the literal goes on. 0 when the line starts outside.
size_t OpenLiteralEnd(std::string_view text, std::string_view closer) {
  if (closer.empty()) return 0;
  size_t close = text.find(closer);
  return close == std::string_view::npos ? text.size() : close + closer.size();
}

// What closes the LongLiteralAt still open at the end of a line that starts
// inside the one `closer` closes (empty: none is open). A known limit: a
// quote inside a comment is read as a literal's.
std::string CloserAtEnd(std::string_view text, std::string closer) {
  size_t i = 0;
  if (!closer.empty()) {
    size_t close = text.find(closer);
    if (close == std::string_view::npos) return closer;
    i = close + closer.size();
  }
  while (i < text.size()) {
    if (text[i] != '"' && text[i] != '\'') {
      ++i;
      continue;
    }
    if (std::optional<LongLiteral> literal = LongLiteralAt(text, i)) {
      if (text.find(literal->closer, literal->body) == std::string_view::npos) {
        return std::move(literal->closer);
      }
    }
    i = LiteralEnd(text, i);
  }
  return "";
}

// What closes the LongLiteralAt open at the start of the file's line `line`
// (counted from 1; empty: none is open), the file read from its top.
std::string CloserBefore(std::string_view contents, int line) {
  std::string closer;
  int at = 1;
  for (std::string_view text : absl::StrSplit(contents, '\n')) {
    if (at >= line) break;
    closer = CloserAtEnd(text, std::move(closer));
    ++at;
  }
  return closer;
}

// A removed or added line of a hunk, and what closes the LongLiteralAt it
// starts inside (empty: none), as the lines before it in its side of the file
// leave it.
struct SideLine {
  const DiffHunkLine *line = nullptr;
  std::string closer;
};

// Whether `c` opens or closes a bracket: whitespace on a bracket's inside is
// layout (a re-wrapped call breaks its line there).
bool IsOpening(char c) { return c == '(' || c == '[' || c == '{'; }
bool IsClosing(char c) { return c == ')' || c == ']' || c == '}'; }

// Whether `text[i]` is a backslash that continues the line (shell, Python and
// C++ alike): only whitespace follows it.
bool IsContinuation(std::string_view text, size_t i) {
  return text[i] == '\\' &&
         absl::StripLeadingAsciiWhitespace(text.substr(i + 1)).empty();
}

// Appends the tokens of `text` to `out`, a space between two of them where
// whitespace (`space`, carried in and out) separates them outside a bracket.
void SqueezeTokens(std::string_view text, std::string &out, bool &space) {
  size_t i = 0;
  while (i < text.size()) {
    if (absl::ascii_isspace(static_cast<unsigned char>(text[i])) ||
        IsContinuation(text, i)) {
      space = true;
      ++i;
      continue;
    }
    // A string or char literal is one token, its whitespace its own.
    size_t end =
        text[i] == '"' || text[i] == '\'' ? LiteralEnd(text, i) : i + 1;
    if (space && !out.empty() && !IsOpening(out.back()) &&
        !IsClosing(text[i])) {
      out += ' ';
    }
    space = false;
    absl::StrAppend(&out, text.substr(i, end - i));
    i = end;
  }
}

// The lines as one text with their layout removed: whitespace (a line break
// and a backslash that continues a line included) collapses to one space
// between two tokens and goes on a bracket's inside, and a string or char
// literal (LiteralEnd: to its closing quote, or the end of its line; a raw
// one across lines) is kept byte for byte. Two lines that squeeze alike
// differ in layout only.
std::string Squeeze(std::span<const SideLine> lines) {
  std::string out;
  bool space = false;  // whitespace before the next token
  for (const SideLine &side : lines) {
    std::string_view text = side.line->text;
    // The rest of a raw string literal opened on an earlier line.
    size_t i = OpenLiteralEnd(text, side.closer);
    absl::StrAppend(&out, text.substr(0, i));
    SqueezeTokens(text.substr(i), out, space);
    // The line break: whitespace, or a raw string literal's own.
    space = CloserAtEnd(text, side.closer).empty();
    if (!space) out += '\n';
  }
  return out;
}

// NormalizeAssertion, for a line that starts inside the raw string literal
// `closer` closes: that literal's rest normalizes to S.
std::string NormalizeFrom(std::string_view text, std::string_view closer) {
  size_t i = OpenLiteralEnd(text, closer);
  if (i == 0) return NormalizeAssertion(text);
  return absl::StrCat("S ", NormalizeAssertion(text.substr(i)));
}

// The test identities the commit adds, anywhere in it.
absl::flat_hash_set<std::string> AddedIdentities(
    const std::vector<FileDiff> &files) {
  absl::flat_hash_set<std::string> added;
  for (const FileDiff &file : files) {
    for (const DiffHunk &hunk : file.hunks) {
      for (size_t i = 0; i < hunk.lines.size(); ++i) {
        const DiffHunkLine &line = hunk.lines[i];
        if (line.marker != '+') continue;
        if (std::optional<std::string> identity =
                IdentityOf(file.path, hunk.lines, i)) {
          added.insert(std::move(*identity));
        }
      }
    }
  }
  return added;
}

// What a removed line of the file's diff declares: the test case it deletes
// (when the commit does not re-add it with the same identity), or none; an
// assertion line is also collected in `removed_assertions`, for the pairing
// with the added lines.
std::optional<WeakensFinding> RemovedLineFinding(
    const FileDiff &file, const std::vector<DiffHunkLine> &lines, size_t i,
    const absl::flat_hash_set<std::string> &added, const std::string &closer,
    std::vector<SideLine> &removed_assertions) {
  const DiffHunkLine &line = lines[i];
  if (std::optional<std::string> identity = IdentityOf(file.path, lines, i)) {
    if (added.contains(*identity)) return std::nullopt;
    return WeakensFinding{
        .kind = WeakensFindingKind::kDeletedTest,
        .name = std::move(*identity),
        .file = file.path,
        .line = line.old_line,
        .old_text = line.text,
    };
  }
  if (IsAssertion(line.text) &&
      !(IsBuildFile(file.path) && IsWiringLine(file, line))) {
    removed_assertions.push_back({.line = &line, .closer = closer});
  }
  return std::nullopt;
}

// The removed and added lines of one hunk of a file's diff, and its removed
// assertion lines.
struct HunkSides {
  std::vector<SideLine> removed;
  std::vector<SideLine> added;
  std::vector<SideLine> assertions;
};

// A line of the pairing of removed and added lines: its text squeezed and
// normalized, and whether it is paired yet.
struct PairLine {
  const DiffHunkLine *line = nullptr;
  size_t hunk = 0;  // the index of its hunk
  std::string squeezed;
  std::string normalized;
  std::string closer;  // what closes the literal its line starts inside
  bool paired = false;
};

std::vector<PairLine> PairLines(const std::vector<HunkSides> &hunks,
                                std::vector<SideLine> HunkSides::*side) {
  std::vector<PairLine> lines;
  for (size_t h = 0; h < hunks.size(); ++h) {
    for (const SideLine &line : hunks[h].*side) {
      std::string squeezed = Squeeze({&line, 1});
      std::string normalized = NormalizeFrom(squeezed, line.closer);
      lines.push_back({.line = line.line,
                       .hunk = h,
                       .squeezed = std::move(squeezed),
                       .normalized = std::move(normalized),
                       .closer = line.closer});
    }
  }
  return lines;
}

// The lines' texts, one per line.
std::string JoinTexts(const std::vector<SideLine> &lines) {
  return absl::StrJoin(lines, "\n", [](std::string *out, const SideLine &line) {
    absl::StrAppend(out, line.line->text);
  });
}

// A side of a hunk squeezed and normalized as one text.
std::string NormalizeSide(const std::vector<SideLine> &lines) {
  if (lines.empty()) return "";
  return NormalizeFrom(Squeeze(lines), lines.front().closer);
}

// Pairs `old_line` with the first unpaired line of `added` that `matches`,
// and returns that line's index; none when no line does.
std::optional<size_t> Pair(
    PairLine &old_line, std::vector<PairLine> &added,
    absl::FunctionRef<bool(const PairLine &new_line)> matches) {
  for (size_t i = 0; i < added.size(); ++i) {
    PairLine &new_line = added[i];
    if (new_line.paired || !matches(new_line)) continue;
    old_line.paired = new_line.paired = true;
    return i;
  }
  return std::nullopt;
}

size_t NameEnd(std::string_view text, size_t i);
bool IsPythonAssert(std::string_view name);
size_t NumberEnd(std::string_view text, size_t i);

// The comment syntax of a file: // in C and C++ files, # in the others.
enum class Lang { kCpp, kHash };

Lang LangOf(std::string_view path) {
  for (std::string_view suffix : {".cc", ".h", ".c", ".cpp", ".hpp"}) {
    if (path.ends_with(suffix)) return Lang::kCpp;
  }
  return Lang::kHash;
}

// The end of the token that starts at `text[i]`: a literal or a comment (of
// the file's syntax, to the end of its line), a name, a number, or one
// character.
size_t TokenEnd(std::string_view text, size_t i, Lang lang) {
  char c = text[i];
  if (c == '"' || c == '\'') return LiteralEnd(text, i);
  bool comment =
      lang == Lang::kCpp ? text.substr(i).starts_with("//") : c == '#';
  if (comment) {
    size_t newline = text.find('\n', i);
    return newline == std::string_view::npos ? text.size() : newline;
  }
  if (absl::ascii_isalpha(static_cast<unsigned char>(c)) || c == '_') {
    return NameEnd(text, i);
  }
  if (absl::ascii_isdigit(static_cast<unsigned char>(c))) {
    return NumberEnd(text, i);
  }
  return i + 1;
}

bool IsAssertionName(std::string_view name) {
  return name.starts_with("EXPECT_") || name.starts_with("ASSERT_") ||
         IsPythonAssert(name);
}

// The assertion call of a text: where its name is, where its parenthesis
// closes (npos when the text ends first) and its top-level arguments (the
// ranges between the commas that are in no bracket and no literal).
struct Call {
  size_t name = 0;
  size_t name_end = 0;
  size_t close = std::string_view::npos;
  std::vector<std::pair<size_t, size_t>> args;
};

// The arguments of the call whose parenthesis opens at `text[open]`.
void SplitArguments(std::string_view text, size_t open, Lang lang, Call &call) {
  size_t depth = 0;
  size_t begin = open + 1;
  for (size_t i = begin; i < text.size();) {
    size_t end = TokenEnd(text, i, lang);
    char c = end == i + 1 ? text[i] : ' ';  // a literal or name is no bracket
    if (IsClosing(c) && depth == 0) {
      call.args.emplace_back(begin, i);
      call.close = i;
      return;
    }
    if (IsClosing(c)) --depth;
    if (IsOpening(c)) ++depth;
    if (c == ',' && depth == 0) {
      call.args.emplace_back(begin, i);
      begin = i + 1;
    }
    i = end;
  }
  call.args.emplace_back(begin, text.size());
}

// The one assertion call of `text`, or none: no assertion name, more than
// one, or a name not followed by a parenthesis.
std::optional<Call> ParseCall(std::string_view text, Lang lang) {
  Call call;
  bool found = false;
  for (size_t i = 0; i < text.size();) {
    size_t end = TokenEnd(text, i, lang);
    if (IsAssertionName(text.substr(i, end - i))) {
      if (found) return std::nullopt;
      found = true;
      call.name = i;
      call.name_end = end;
    }
    i = end;
  }
  if (!found) return std::nullopt;
  std::string_view rest =
      absl::StripLeadingAsciiWhitespace(text.substr(call.name_end));
  if (!rest.starts_with('(')) return std::nullopt;
  SplitArguments(text, text.size() - rest.size(), lang, call);
  return call;
}

// Whether `arg` is only literals: one number (a minus sign before it
// allowed), or one or several adjacent string or char literals.
bool IsLiteralArg(std::string_view arg) {
  arg = absl::StripAsciiWhitespace(arg);
  if (arg.starts_with('-')) {
    arg = absl::StripLeadingAsciiWhitespace(arg.substr(1));
  }
  if (arg.find_first_of("0123456789") == 0) {
    return NumberEnd(arg, 0) == arg.size();
  }
  bool any = false;
  while (!arg.empty()) {
    constexpr size_t kMaxPrefix = 3;  // u8R at most
    // A literal's quote, after at most an encoding or raw prefix.
    size_t quote = arg.find_first_of("\"'");
    if (quote > kMaxPrefix || arg.substr(0, quote).find_first_not_of(
                                  "uU8LRbBr") != std::string_view::npos) {
      return false;
    }
    arg.remove_prefix(LiteralEnd(arg, quote));
    arg = absl::StripLeadingAsciiWhitespace(arg);
    any = true;
  }
  return any;
}

// The Python assert methods of equal strength: one may become another.
constexpr std::array<std::string_view, 5> kPythonEquality = {
    "assertEqual", "assertListEqual", "assertDictEqual", "assertSequenceEqual",
    "assertTupleEqual"};

// The group of an assertion name that expects an exact value and may become
// another of its group, or empty: EQ and STREQ, the Python equality methods.
std::string_view EqualityGroup(std::string_view name) {
  if (name.starts_with("EXPECT_") || name.starts_with("ASSERT_")) {
    std::string_view suffix = name.substr(std::string_view("EXPECT_").size());
    return suffix == "EQ" || suffix == "STREQ" ? "eq" : "";
  }
  return absl::c_linear_search(kPythonEquality, name) ? "pyeq" : "";
}

// The group of TRUE and FALSE (assertTrue and assertFalse), or empty.
std::string_view TruthGroup(std::string_view name) {
  if (name.starts_with("EXPECT_") || name.starts_with("ASSERT_")) {
    std::string_view suffix = name.substr(std::string_view("EXPECT_").size());
    return suffix == "TRUE" || suffix == "FALSE" ? "truth" : "";
  }
  return name == "assertTrue" || name == "assertFalse" ? "pytruth" : "";
}

// Whether the argument `k` of the call is complete: a comma or the closing
// parenthesis ends it within the text.
bool IsComplete(const Call &call, size_t k) {
  return k + 1 < call.args.size() || call.close != std::string_view::npos;
}

// One side of a changed line or hunk: its text (past the literal it starts
// inside), the file it is in and its line there.
struct ChangeSide {
  std::string_view text;
  std::string_view contents;
  int line = 0;
};

// The text with its call masked, or empty when it is no call that can be
// free: the call's name is replaced by its group, and in an EQ or STREQ
// (Python equality) call every complete argument of only literals by a
// mark. A TRUE or FALSE call keeps its arguments, so only its name is
// masked. Two texts are free of each other when their masks are the same
// and not empty: the text outside the arguments, the number of arguments and
// every argument that is not only literals are then the same.
std::string MaskedCall(std::string_view text, Lang lang) {
  std::optional<Call> call = ParseCall(text, lang);
  if (!call) return "";
  std::string_view name = text.substr(call->name, call->name_end - call->name);
  std::string_view group = EqualityGroup(name);
  bool literals = !group.empty();
  if (!literals) group = TruthGroup(name);
  if (group.empty()) return "";
  std::string masked = absl::StrCat(text.substr(0, call->name), group);
  size_t at = call->name_end;
  for (size_t k = 0; literals && k < call->args.size(); ++k) {
    auto [begin, end] = call->args[k];
    if (!IsComplete(*call, k) ||
        !IsLiteralArg(text.substr(begin, end - begin))) {
      continue;
    }
    absl::StrAppend(&masked, text.substr(at, begin - at), "\1");
    at = end;
  }
  absl::StrAppend(&masked, text.substr(at));
  return masked;
}

// Whether `to` is `from` with only its literal arguments changed, or a swap
// of TRUE and FALSE with the rest the same (MaskedCall).
bool CallsFree(std::string_view from, std::string_view to, Lang lang) {
  std::string masked = MaskedCall(from, lang);
  return !masked.empty() && masked == MaskedCall(to, lang);
}

// Whether `text` is only string literals (an expected-output line, a row of
// a table); commas and semicolons may separate them.
bool IsLiteralLine(std::string_view text) {
  text = absl::StripAsciiWhitespace(text);
  bool any = false;
  while (text.starts_with('"') || text.starts_with('\'')) {
    text.remove_prefix(LiteralEnd(text, 0));
    text.remove_prefix(
        std::min(text.find_first_not_of(" \t\n,;"), text.size()));
    any = true;
  }
  return any && text.empty();
}

// A bracket open at some point of a file, and where the assertion name it
// follows starts (npos when it follows none).
struct OpenBracket {
  size_t at = 0;
  size_t macro = std::string_view::npos;
};

// The offset of the assertion name that the parenthesis at `text[at]`
// follows, or npos.
size_t MacroBefore(std::string_view text, size_t at) {
  if (text[at] != '(') return std::string_view::npos;
  size_t begin = at;
  while (begin > 0 &&
         (absl::ascii_isalnum(static_cast<unsigned char>(text[begin - 1])) ||
          text[begin - 1] == '_')) {
    --begin;
  }
  return IsAssertionName(text.substr(begin, at - begin))
             ? begin
             : std::string_view::npos;
}

// The brackets open at `contents[target]`, outermost first; none when the
// offset is inside a literal or comment.
std::optional<std::vector<OpenBracket>> OpenBracketsAt(
    std::string_view contents, size_t target, Lang lang) {
  std::vector<OpenBracket> open;
  for (size_t i = 0; i < target;) {
    size_t end = TokenEnd(contents, i, lang);
    if (end > target) return std::nullopt;
    if (end == i + 1 && IsOpening(contents[i])) {
      open.push_back({.at = i, .macro = MacroBefore(contents, i)});
    } else if (end == i + 1 && IsClosing(contents[i]) && !open.empty()) {
      open.pop_back();
    }
    i = end;
  }
  return open;
}

// The end of the bracket that opens at `text[open]`, past its closer.
size_t BracketEnd(std::string_view text, size_t open, Lang lang) {
  int depth = 0;
  for (size_t i = open; i < text.size();) {
    size_t end = TokenEnd(text, i, lang);
    if (end == i + 1 && IsOpening(text[i])) ++depth;
    if (end == i + 1 && IsClosing(text[i]) && --depth == 0) return i + 1;
    i = end;
  }
  return text.size();
}

// An assertion statement, and the offset in it of the line asked for.
struct Statement {
  std::string text;
  size_t offset = 0;
};

// The assertion statement that encloses line `line` (counted from 1) of
// `contents`: the innermost open parenthesis above it that follows an
// assertion name, through its closing one. None when `contents` is not
// read, no such parenthesis is open, or the line starts inside a literal.
std::optional<Statement> EnclosingStatement(std::string_view contents, int line,
                                            Lang lang) {
  if (contents.empty()) return std::nullopt;
  size_t target = 0;
  for (int l = 1; l < line; ++l) {
    size_t newline = contents.find('\n', target);
    if (newline == std::string_view::npos) return std::nullopt;
    target = newline + 1;
  }
  std::optional<std::vector<OpenBracket>> open =
      OpenBracketsAt(contents, target, lang);
  if (!open) return std::nullopt;
  for (size_t k = open->size(); k > 0; --k) {
    const OpenBracket &bracket = (*open)[k - 1];
    if (bracket.macro == std::string_view::npos) continue;
    size_t end = BracketEnd(contents, bracket.at, lang);
    return Statement{.text = std::string(
                         contents.substr(bracket.macro, end - bracket.macro)),
                     .offset = target - bracket.macro};
  }
  return std::nullopt;
}

// The group of the statement's call (empty when none) if the statement's
// offset lies in a complete argument of only literals, else empty. The
// statement starts at its call's name, and the offset, the start of a line
// inside the call, is before the end of the call's last argument.
std::string_view LiteralLineGroup(const std::optional<Statement> &statement,
                                  Lang lang) {
  if (!statement) return "";
  std::string_view text = statement->text;
  Call call;
  call.name_end = NameEnd(text, 0);
  SplitArguments(text, call.name_end, lang, call);
  auto arg = absl::c_find_if(call.args, [&statement](const auto &range) {
    return statement->offset < range.second;
  });
  size_t k = static_cast<size_t>(arg - call.args.begin());
  bool literal =
      IsComplete(call, k) &&
      IsLiteralArg(text.substr(arg->first, arg->second - arg->first));
  return literal ? EqualityGroup(text.substr(0, call.name_end)) : "";
}

// Whether a line of only literals changes inside an argument of only
// literals of an EQ or STREQ (Python equality) statement, as the file's
// contents show it on both sides.
bool LiteralLinesFree(const ChangeSide &from, const ChangeSide &to, Lang lang) {
  std::string_view group = LiteralLineGroup(
      EnclosingStatement(from.contents, from.line, lang), lang);
  return !group.empty() &&
         group == LiteralLineGroup(
                      EnclosingStatement(to.contents, to.line, lang), lang);
}

// Whether the change from `from` to `to` is a finding. When in doubt it is:
// it is free only for lines of calls (CallsFree) or of only literals
// (LiteralLinesFree) that change nothing but a literal argument.
bool IsLooser(const ChangeSide &from, const ChangeSide &to, Lang lang) {
  if (IsLiteralLine(from.text)) return !LiteralLinesFree(from, to, lang);
  return !CallsFree(from.text, to.text, lang);
}

// The side of a line that squeezes to `line.squeezed` in `contents`.
ChangeSide SideOf(const PairLine &line, std::string_view contents,
                  bool old_side) {
  std::string_view text = line.squeezed;
  text.remove_prefix(OpenLiteralEnd(text, line.closer));
  return {.text = text,
          .contents = contents,
          .line = old_side ? line.line->old_line : line.line->new_line};
}

// The added line that `old_line` pairs with, and whether the change is
// looser: the first unpaired added line that normalizes alike but squeezes
// otherwise and makes a finding, or else the first that does not, so an
// earlier exact line does not hide a loosening. None when no line does.
struct Partner {
  size_t index = 0;
  bool looser = false;
};

std::optional<Partner> PairChanged(PairLine &old_line,
                                   std::vector<PairLine> &added,
                                   const FileDiff &file, Lang lang) {
  ChangeSide from = SideOf(old_line, file.old_contents, true);
  std::optional<Partner> partner;
  for (size_t i = 0; i < added.size(); ++i) {
    const PairLine &new_line = added[i];
    if (new_line.paired || new_line.normalized != old_line.normalized ||
        new_line.squeezed == old_line.squeezed) {
      continue;
    }
    bool looser =
        IsLooser(from, SideOf(new_line, file.new_contents, false), lang);
    if (looser) {
      partner = Partner{.index = i, .looser = true};
      break;
    }
    if (!partner) partner = Partner{.index = i, .looser = false};
  }
  if (partner) old_line.paired = added[partner->index].paired = true;
  return partner;
}

// Whether the hunk, whose removed and added sides normalize alike as a
// whole, changes more than a literal argument.
bool HunkIsLooser(const FileDiff &file, const HunkSides &hunk, Lang lang) {
  std::string removed = Squeeze(hunk.removed);
  std::string added = Squeeze(hunk.added);
  const SideLine &first_removed = hunk.removed.front();
  const SideLine &first_added = hunk.added.front();
  std::string_view removed_text = removed;
  std::string_view added_text = added;
  removed_text.remove_prefix(
      OpenLiteralEnd(removed_text, first_removed.closer));
  added_text.remove_prefix(OpenLiteralEnd(added_text, first_added.closer));
  return IsLooser({.text = removed_text,
                   .contents = file.old_contents,
                   .line = first_removed.line->old_line},
                  {.text = added_text,
                   .contents = file.new_contents,
                   .line = first_added.line->new_line},
                  lang);
}

// The expected values a file's diff changes in a looser assertion. A hunk
// that only moves whitespace changes none. Of the others, each removed
// assertion line pairs first with an added line of its own hunk that
// squeezes alike (two hunks that swap two values do not pair), then with an
// added line that normalizes alike but squeezes otherwise (PairChanged): a
// finding when IsLooser. A hunk with an unpaired removed assertion line
// whose two sides normalize alike as a whole is re-wrapped with a changed
// literal or operator: one finding for the hunk, when IsLooser.
std::vector<WeakensFinding> ChangedValues(const FileDiff &file,
                                          std::vector<HunkSides> hunks) {
  Lang lang = LangOf(file.path);
  std::erase_if(hunks, [](const HunkSides &hunk) {
    return Squeeze(hunk.removed) == Squeeze(hunk.added);
  });
  std::vector<PairLine> removed = PairLines(hunks, &HunkSides::assertions);
  std::vector<PairLine> added = PairLines(hunks, &HunkSides::added);
  for (PairLine &old_line : removed) {
    Pair(old_line, added, [&old_line](const PairLine &new_line) {
      return new_line.hunk == old_line.hunk &&
             new_line.squeezed == old_line.squeezed;
    });
  }
  std::vector<WeakensFinding> findings;
  for (PairLine &old_line : removed) {
    if (old_line.paired) continue;
    std::optional<Partner> partner = PairChanged(old_line, added, file, lang);
    if (!partner || !partner->looser) continue;
    findings.push_back(WeakensFinding{
        .kind = WeakensFindingKind::kChangedValue,
        .file = file.path,
        .line = old_line.line->old_line,
        .old_text = old_line.line->text,
        .new_text = added[partner->index].line->text,
    });
  }
  for (size_t h = 0; h < hunks.size(); ++h) {
    const HunkSides &hunk = hunks[h];
    bool unpaired = absl::c_any_of(removed, [h](const PairLine &line) {
      return line.hunk == h && !line.paired;
    });
    if (!unpaired || NormalizeSide(hunk.removed) != NormalizeSide(hunk.added) ||
        !HunkIsLooser(file, hunk, lang)) {
      continue;
    }
    findings.push_back(WeakensFinding{
        .kind = WeakensFindingKind::kChangedValue,
        .file = file.path,
        .line = hunk.removed.front().line->old_line,
        .old_text = JoinTexts(hunk.removed),
        .new_text = JoinTexts(hunk.added),
    });
  }
  return findings;
}

// Appends the findings of `more` whose added line no finding of `findings`
// has: a changed value the line pairing found is not reported twice.
void AppendNew(std::vector<WeakensFinding> more,
               std::vector<WeakensFinding> &findings) {
  size_t known = findings.size();
  for (WeakensFinding &finding : more) {
    bool seen = std::any_of(
        findings.begin(), findings.begin() + static_cast<ptrdiff_t>(known),
        [&](const WeakensFinding &f) {
          return !f.new_text.empty() && f.new_text == finding.new_text;
        });
    if (!seen) findings.push_back(std::move(finding));
  }
}

// The findings of one file's diff: the test cases it deletes (not re-added
// with the same identity in the commit) and the expected values it changes.
std::vector<WeakensFinding> FileFindings(
    const FileDiff &file, const absl::flat_hash_set<std::string> &added,
    const absl::flat_hash_set<std::string> &macros) {
  std::vector<WeakensFinding> findings;
  std::vector<HunkSides> hunks;
  for (const DiffHunk &hunk : file.hunks) {
    HunkSides &sides = hunks.emplace_back();
    // What closes the literal open on each side, from the file's top to the
    // hunk, then line by line.
    std::string old_closer = CloserBefore(file.old_contents, hunk.old_start);
    std::string new_closer = CloserBefore(file.new_contents, hunk.new_start);
    for (size_t i = 0; i < hunk.lines.size(); ++i) {
      const DiffHunkLine &line = hunk.lines[i];
      if (line.marker == '+') {
        sides.added.push_back({.line = &line, .closer = new_closer});
        new_closer = CloserAtEnd(line.text, new_closer);
        continue;
      }
      if (line.marker != '-') {
        old_closer = CloserAtEnd(line.text, old_closer);
        new_closer = CloserAtEnd(line.text, new_closer);
        continue;
      }
      sides.removed.push_back({.line = &line, .closer = old_closer});
      if (std::optional<WeakensFinding> finding = RemovedLineFinding(
              file, hunk.lines, i, added, old_closer, sides.assertions)) {
        findings.push_back(std::move(*finding));
      }
      old_closer = CloserAtEnd(line.text, old_closer);
    }
  }
  std::vector<WeakensFinding> changed = ChangedValues(file, std::move(hunks));
  findings.insert(findings.end(), changed.begin(), changed.end());
  if (IsBuildFile(file.path)) {
    AppendNew(BuildFindings(file, macros), findings);
  }
  return findings;
}

// What a commit's diff does to the tests: the test cases it deletes (not
// re-added with the same identity in the commit) and the expected values it
// changes (ChangedValues).
std::vector<WeakensFinding> Findings(
    const std::vector<FileDiff> &files,
    const absl::flat_hash_set<std::string> &macros) {
  std::vector<WeakensFinding> findings;
  absl::flat_hash_set<std::string> added = AddedIdentities(files);
  for (const FileDiff &file : files) {
    std::vector<WeakensFinding> file_findings =
        FileFindings(file, added, macros);
    findings.insert(findings.end(), file_findings.begin(), file_findings.end());
  }
  return findings;
}

// Whether `c` is a suffix of a numeric literal: u/U/l/L/f/F.
bool IsNumberSuffix(char c) {
  return c == 'u' || c == 'U' || c == 'l' || c == 'L' || c == 'f' || c == 'F';
}

// Whether `text[i]` starts a hex literal: the 0x or 0X.
bool IsHexStart(std::string_view text, size_t i) {
  return i + 1 < text.size() && text[i] == '0' &&
         (text[i + 1] == 'x' || text[i + 1] == 'X');
}

// The end of the run of digits that starts at `text[i]`, `is_digit` saying
// which characters are digits: a `'` between two digits is a separator
// (1'000, 0xDEAD'BEEF), part of the run.
size_t DigitsEnd(std::string_view text, size_t i,
                 bool (*is_digit)(unsigned char)) {
  auto digit_at = [&](size_t k) {
    return k < text.size() && is_digit(static_cast<unsigned char>(text[k]));
  };
  auto separator_at = [&](size_t k) {
    // Inside a run the character before a quote is a digit, so only the
    // digit after it is checked; 0x'1, invalid in C++ and Python, reads as one
    // number.
    return k < text.size() && text[k] == '\'' && digit_at(k + 1);
  };
  while (digit_at(i) || separator_at(i)) {
    ++i;
  }
  return i;
}

// The end of the decimal literal that starts at `text[i]`: the digits, and
// the digits after a decimal point.
size_t DecimalEnd(std::string_view text, size_t i) {
  i = DigitsEnd(text, i, absl::ascii_isdigit);
  if (i < text.size() && text[i] == '.') {
    i = DigitsEnd(text, i + 1, absl::ascii_isdigit);
  }
  return i;
}

// The end of the numeric literal that starts at `text[i]`: hex or decimal,
// with its digit separators, and the u/U/l/L/f/F suffixes. A name such as u8
// is read whole by NameEnd, so a quote after it opens a char literal.
size_t NumberEnd(std::string_view text, size_t i) {
  size_t j = 0;
  if (IsHexStart(text, i)) {
    j = DigitsEnd(text, i + 2, absl::ascii_isxdigit);
  } else {
    j = DecimalEnd(text, i);
  }
  while (j < text.size() && IsNumberSuffix(text[j])) {
    ++j;
  }
  return j;
}

size_t NameEnd(std::string_view text, size_t i) {
  size_t j = i;
  while (j < text.size() &&
         (absl::ascii_isalnum(static_cast<unsigned char>(text[j])) ||
          text[j] == '_')) {
    ++j;
  }
  return j;
}

// Whether `name` is a Python assert method (assertEqual, assertNotEqual, ...):
// `assert` followed by a capital, the operator the method asserts.
bool IsPythonAssert(std::string_view name) {
  constexpr std::string_view kAssert = "assert";
  if (name.size() <= kAssert.size() || !name.starts_with(kAssert)) {
    return false;
  }
  unsigned char c = static_cast<unsigned char>(name[kAssert.size()]);
  return absl::ascii_isupper(c);
}

// The name that starts at `text[i]`, appended to `out`: an EXPECT_ or ASSERT_
// macro normalizes to M, a Python assert method to `assert` (its operator
// absorbed), the rest stays; the end of the name.
size_t AppendName(std::string &out, std::string_view text, size_t i) {
  size_t j = NameEnd(text, i);
  std::string_view name = text.substr(i, j - i);
  if (absl::StartsWith(name, "EXPECT_") || absl::StartsWith(name, "ASSERT_")) {
    out += 'M';
  } else if (IsPythonAssert(name)) {
    out += "assert";
  } else {
    absl::StrAppend(&out, name);
  }
  return j;
}

// The first characters of a commit id, as the reports quote them (the width
// the test-first check chose).
std::string ShortId(std::string_view id) {
  return std::string(id.substr(0, std::min(id.size(), kShortIdLength)));
}

// The hunk header line, appended to the last file of the diff: an error when
// the diff has no file yet or the header cannot be read.
absl::Status AppendHunk(std::string_view line, std::vector<FileDiff> &files) {
  if (files.empty()) {
    return InternalErrorBuilder()
           << "a hunk before any file of git diff: " << line;
  }
  std::optional<DiffHunk> hunk = ParseHunkHeader(line);
  if (!hunk.has_value()) {
    return InternalErrorBuilder()
           << "unreadable hunk header of git diff: " << line;
  }
  files.back().hunks.push_back(std::move(*hunk));
  return absl::OkStatus();
}

// Whether `line` is a line of the hunk `hunk`: it adds the line to it and
// counts its sign into `added` and `removed`. False is a file-level line,
// which ends the hunk.
bool HunkLineOf(std::string_view line, DiffHunk &hunk, int &added,
                int &removed) {
  char marker = line.front();
  if (marker != '-' && marker != '+' && marker != ' ' && marker != '\\') {
    return false;
  }
  if (marker == '\\') return true;  // `\ No newline at end of file`
  DiffHunkLine hunk_line;
  hunk_line.marker = marker;
  hunk_line.text = std::string(line.substr(1));
  if (marker == '-') {
    hunk_line.old_line = hunk.old_start + removed;
    ++removed;
  } else if (marker == '+') {
    hunk_line.new_line = hunk.new_start + added;
    ++added;
  } else {
    hunk_line.old_line = hunk.old_start + removed;
    hunk_line.new_line = hunk.new_start + added;
    ++added;
    ++removed;
  }
  hunk.lines.push_back(std::move(hunk_line));
  return true;
}

// One line of the diff read while a hunk is open: true when the line is
// consumed at the hunk level (an empty line, a new hunk header or a hunk
// line), false when it is file-level and ends the hunk. An error Status is an
// unreadable hunk header.
absl::StatusOr<bool> HunkLevel(std::string_view line,
                               std::vector<FileDiff> &files, int &added,
                               int &removed) {
  if (line.empty()) return true;  // the end of the diff, not a hunk line
  if (line.size() >= 2 && line[0] == '@' && line[1] == '@') {
    RETURN_IF_ERROR(AppendHunk(line, files));
    added = 0;
    removed = 0;
    return true;
  }
  return HunkLineOf(line, files.back().hunks.back(), added, removed);
}

// The macros that are test rules at revision `id`, read from its .bzl files
// (JudgedMacros); empty, and no git call made, when the commit changes no
// BUILD file.
absl::StatusOr<absl::flat_hash_set<std::string>> JudgedMacrosAt(
    CommandRunner &runner, const std::string &id,
    const std::vector<FileDiff> &files) {
  if (!absl::c_any_of(
          files, [](const FileDiff &file) { return IsBuildFile(file.path); })) {
    return absl::flat_hash_set<std::string>();
  }
  ASSIGN_OR_RETURN(std::string listing, Capture(runner, {"git", "ls-tree", "-r",
                                                         "--name-only", id}));
  std::vector<std::string> texts;
  for (std::string_view path : absl::StrSplit(listing, '\n')) {
    if (!path.ends_with(".bzl")) continue;
    ASSIGN_OR_RETURN(std::string text, FileAt(runner, id, path));
    texts.push_back(std::move(text));
  }
  return JudgedMacros(texts);
}

// A test case a file declares: its name and the lines (counted from 1) of
// its declaration to its end.
struct DeclaredCase {
  int first = 0;
  int last = 0;
  std::string name;
};

// The braces `text` opens less those it closes, outside string and char
// literals.
int BraceBalance(std::string_view text) {
  int balance = 0;
  char quote = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    char c = text[i];
    if (quote != 0) {
      if (c == '\\') {
        ++i;
      } else if (c == quote) {
        quote = 0;
      }
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '{') {
      ++balance;
    } else if (c == '}') {
      --balance;
    }
  }
  return balance;
}

// The index of the last line of the case declared at `lines[first]`: where
// the braces its declaration opens close, or for a Python function the last
// line more indented than the declaration; the file's last line when they
// never close.
size_t CaseEnd(std::string_view path,
               const std::vector<std::string_view> &lines, size_t first) {
  if (path.ends_with(".py")) {
    size_t indent = lines[first].find_first_not_of(" \t");
    size_t last = first;
    for (size_t i = first + 1; i < lines.size(); ++i) {
      size_t at = lines[i].find_first_not_of(" \t");
      if (at == std::string_view::npos) continue;
      if (at <= indent) break;
      last = i;
    }
    return last;
  }
  int depth = 0;
  bool opened = false;
  for (size_t i = first; i < lines.size(); ++i) {
    depth += BraceBalance(lines[i]);
    opened = opened || absl::StrContains(lines[i], '{');
    if (opened && depth <= 0) return i;
  }
  return lines.size() - 1;
}

// The test cases `contents` of the file `path` declares, in order.
std::vector<DeclaredCase> DeclaredCases(std::string_view path,
                                        std::string_view contents) {
  std::vector<std::string_view> lines = absl::StrSplit(contents, '\n');
  std::vector<DeclaredCase> cases;
  for (size_t i = 0; i < lines.size(); ++i) {
    std::vector<DiffHunkLine> one = {{.text = std::string(lines[i])}};
    std::optional<std::string> identity = IdentityOf(path, one, 0);
    if (!identity) continue;
    cases.push_back({.first = static_cast<int>(i) + 1,
                     .last = static_cast<int>(CaseEnd(path, lines, i)) + 1,
                     .name = std::move(*identity)});
  }
  return cases;
}

// Names, in the findings of a commit's non-BUILD test sources (a loosened
// expectation is not among them), the test case
// each is about (WeakensFinding::test_case): a deleted case itself, a changed
// value's case whose own lines (its declaration to its closing brace) hold its
// line in the file before the commit; a changed value outside every case (a
// helper, a fixture, a table) is about none.
void NameCases(const std::vector<FileDiff> &files,
               std::vector<WeakensFinding> &findings) {
  for (WeakensFinding &finding : findings) {
    if (IsBuildFile(finding.file)) {
      continue;
    }
    if (finding.kind == WeakensFindingKind::kDeletedTest) {
      finding.test_case = finding.name;
      continue;
    }
    auto file = absl::c_find_if(files, [&](const FileDiff &candidate) {
      return candidate.path == finding.file;
    });
    for (const DeclaredCase &declared :
         DeclaredCases(finding.file, file->old_contents)) {
      if (declared.first <= finding.line && finding.line <= declared.last) {
        finding.test_case = declared.name;
      }
    }
  }
}

// The findings that are about a test case `base` has, or about no case: a
// case the slice adds has nothing to weaken however often the slice changes
// it, and one it adds and deletes is no deletion.
absl::StatusOr<std::vector<WeakensFinding>> DropAddedCases(
    CommandRunner &runner, const std::string &base,
    std::vector<WeakensFinding> findings) {
  absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>> at_base;
  std::vector<WeakensFinding> kept;
  for (WeakensFinding &finding : findings) {
    if (!finding.test_case.empty()) {
      auto at = at_base.find(finding.file);
      if (at == at_base.end()) {
        ASSIGN_OR_RETURN(std::string contents,
                         FileAt(runner, base, finding.file));
        absl::flat_hash_set<std::string> names;
        for (DeclaredCase &declared : DeclaredCases(finding.file, contents)) {
          names.insert(std::move(declared.name));
        }
        at = at_base.emplace(finding.file, std::move(names)).first;
      }
      if (!at->second.contains(finding.test_case)) continue;
    }
    kept.push_back(std::move(finding));
  }
  return kept;
}

// Removes from the BUILD.bazel or .bzl `file` of the commit `id` the lines
// that name the same target or value as a line they replace
// (SameTargetFiles), reading at `id` the files that judgement wants.
absl::Status ElideSameTarget(CommandRunner &runner, const std::string &id,
                             FileDiff &file) {
  if (!IsBuildFile(file.path) && !file.path.ends_with(".bzl")) {
    return absl::OkStatus();
  }
  FileTexts texts;
  // Each round reads files not read before, from the finite set of labels
  // and sources of the diff and the (bounded) chains of its aliases.
  for (;;) {
    std::vector<std::string> wanted = SameTargetFiles(file, texts);
    if (wanted.empty()) break;
    for (std::string &path : wanted) {
      bool at_parent = path.starts_with(kAtParent);
      ASSIGN_OR_RETURN(
          std::string text,
          at_parent ? FileAt(runner, absl::StrCat(id, "^"),
                             std::string_view(path).substr(kAtParent.size()))
                    : FileAt(runner, id, path));
      texts[std::move(path)] = std::move(text);
    }
  }
  DropSameTarget(file, texts, InputKeysOf(WeakensInputKeyTable()));
  return absl::OkStatus();
}

// What the commit `id` does to the tests and the expectation files: the test
// sources' findings, then the files' (weakens_lists.h). The test-source checks
// look at the commit's test area only (IsTestFile): a
// reworded string in production code is no changed expectation. The expectation
// files are read whatever their directory.
absl::StatusOr<std::vector<WeakensFinding>> CommitFindings(
    CommandRunner &runner, const std::string &id) {
  ASSIGN_OR_RETURN(
      std::string diff,
      Capture(runner, {"git", "diff-tree", "-p", "-U0", "--no-commit-id",
                       "--no-renames", "--root", id}));
  ASSIGN_OR_RETURN(std::vector<FileDiff> files, ParseWeakensDiff(diff));
  std::vector<FileDiff> tests;
  std::vector<FileDiff> lists;
  std::vector<WeakensFinding> loosened;
  for (FileDiff &file : files) {
    bool is_test = IsTestFile(file.path);
    bool is_list = IsListFile(file.path);
    bool is_skips = IsSkipFile(file.path);
    if (!is_test && !is_list && !is_skips) continue;
    ASSIGN_OR_RETURN(file.old_contents,
                     FileAt(runner, absl::StrCat(id, "^"), file.path));
    ASSIGN_OR_RETURN(file.new_contents, FileAt(runner, id, file.path));
    if (is_skips) {
      std::vector<WeakensFinding> found = SkipFindings(file);
      loosened.insert(loosened.end(), found.begin(), found.end());
    }
    if (is_list) lists.push_back(file);
    if (is_test) tests.push_back(std::move(file));
  }
  // The targets the commit adds, wherever its BUILD files are: a need row of
  // one of them is no loosening.
  absl::flat_hash_set<std::string> added_targets;
  for (const FileDiff &file : tests) {
    absl::flat_hash_set<std::string> added = AddedTargets(file);
    added_targets.insert(added.begin(), added.end());
  }
  for (const FileDiff &file : lists) {
    std::vector<WeakensFinding> found = ListFindings(file, added_targets);
    loosened.insert(loosened.end(), found.begin(), found.end());
  }
  for (FileDiff &file : tests) {
    RETURN_IF_ERROR(ElideSameTarget(runner, id, file));
  }
  ASSIGN_OR_RETURN(absl::flat_hash_set<std::string> macros,
                   JudgedMacrosAt(runner, id, tests));
  std::vector<WeakensFinding> findings = Findings(tests, macros);
  NameCases(tests, findings);
  findings.insert(findings.end(), loosened.begin(), loosened.end());
  return findings;
}

}  // namespace

std::optional<std::string> GtestCase(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  if (line.starts_with("//") || line.starts_with("*")) return std::nullopt;
  for (std::string_view prefix : kGtestPrefixes) {
    if (!absl::ConsumePrefix(&line, prefix)) continue;
    line = line.substr(0, line.find(')'));
    size_t comma = line.find(',');
    if (comma == std::string_view::npos) continue;
    std::string suite =
        std::string(absl::StripAsciiWhitespace(line.substr(0, comma)));
    std::string case_name =
        std::string(absl::StripAsciiWhitespace(line.substr(comma + 1)));
    if (suite.empty() || case_name.empty()) continue;
    return absl::StrCat(suite, ".", case_name);
  }
  return std::nullopt;
}

std::optional<std::string> PythonTest(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  if (!absl::ConsumePrefix(&line, "def ")) return std::nullopt;
  size_t paren = line.find('(');
  if (paren == std::string_view::npos) return std::nullopt;
  std::string name =
      std::string(absl::StripAsciiWhitespace(line.substr(0, paren)));
  if (!name.empty() && name.starts_with("test_")) return name;
  return std::nullopt;
}

std::optional<std::string> ShellTest(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  absl::ConsumePrefix(&line, "function ");
  std::string name = ConsumeName(line);
  line = absl::StripLeadingAsciiWhitespace(line);
  if (absl::ConsumePrefix(&line, "(")) {
    line = absl::StripLeadingAsciiWhitespace(line);
    if (!absl::ConsumePrefix(&line, ")")) return std::nullopt;
  }
  line = absl::StripLeadingAsciiWhitespace(line);
  if (!absl::ConsumePrefix(&line, "{")) return std::nullopt;
  if (name.starts_with("test_") || name.ends_with("_test") ||
      name.starts_with("check_")) {
    return name;
  }
  return std::nullopt;
}

std::optional<std::string> StarlarkTest(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  std::string name = ConsumeName(line);
  if (!name.empty() && name.ends_with("_test") && !line.empty() &&
      line.front() == '(') {
    return name;
  }
  return std::nullopt;
}

std::optional<std::string> NameAttribute(std::span<const std::string> lines) {
  for (const std::string &raw : lines) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (!absl::ConsumePrefix(&line, "name")) continue;
    line = absl::StripLeadingAsciiWhitespace(line);
    if (!absl::ConsumePrefix(&line, "=")) continue;
    line = absl::StripLeadingAsciiWhitespace(line);
    if (line.empty()) continue;
    char quote = line.front();
    if (quote != '"' && quote != '\'') continue;
    size_t end = line.find(quote, 1);
    if (end == std::string_view::npos) continue;
    return std::string(line.substr(1, end - 1));
  }
  return std::nullopt;
}

bool IsAssertion(std::string_view line) {
  line = absl::StripAsciiWhitespace(line);
  if (line.starts_with('"') || line.starts_with('\'')) return true;
  return absl::StrContains(line, "EXPECT_") ||
         absl::StrContains(line, "ASSERT_") ||
         absl::StrContains(line, "self.assert");
}

std::string NormalizeAssertion(std::string_view text) {
  std::string out;
  size_t i = 0;
  while (i < text.size()) {
    char c = text[i];
    if (c == '"' || c == '\'') {
      // A string or char literal: the literals of the line are what two
      // assertions may differ in.
      out += 'S';
      i = LiteralEnd(text, i);
      continue;
    }
    if (absl::ascii_isdigit(static_cast<unsigned char>(c))) {
      // A numeric literal. A digit inside a name is the name's (the name
      // branch consumes it), so foo1 stays whole.
      out += 'N';
      i = NumberEnd(text, i);
      continue;
    }
    if (absl::ascii_isalpha(static_cast<unsigned char>(c)) || c == '_') {
      // A name: an EXPECT_ or ASSERT_ macro normalizes to M, the rest stays.
      i = AppendName(out, text, i);
      continue;
    }
    if (absl::ascii_isspace(static_cast<unsigned char>(c))) {
      out += ' ';
    } else {
      out += c;
    }
    ++i;
  }
  return std::string(absl::StripAsciiWhitespace(out));
}

namespace {

bool HasLineStarting(std::string_view message, std::string_view prefix) {
  return absl::c_any_of(absl::StrSplit(message, '\n'),
                        [prefix](std::string_view line) {
                          return absl::StartsWith(line, prefix);
                        });
}

}  // namespace

std::optional<std::string> WeakensWaiver(std::string_view message) {
  message = absl::StripTrailingAsciiWhitespace(message);
  std::vector<std::string_view> lines;
  for (std::string_view line : absl::StrSplit(message, '\n')) {
    lines.push_back(line);
  }
  // The last non-empty line, and the start of the paragraph that holds it.
  size_t last = lines.size();
  while (last > 0 && absl::StripAsciiWhitespace(lines[last - 1]).empty()) {
    --last;
  }
  if (last == 0) return std::nullopt;
  size_t first = last;
  while (first > 0 && !absl::StripAsciiWhitespace(lines[first - 1]).empty()) {
    --first;
  }
  for (size_t at = first; at < last; ++at) {
    std::string_view line = lines[at];
    if (!absl::ConsumePrefix(&line, "Weakens:")) continue;
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty()) return std::string(line);
  }
  return std::nullopt;
}

absl::StatusOr<std::vector<FileDiff>> ParseWeakensDiff(std::string_view diff) {
  std::vector<FileDiff> files;
  bool in_hunk = false;
  int added = 0;    // the + lines of the hunk being read, so far
  int removed = 0;  // and the - lines
  for (std::string_view line : absl::StrSplit(diff, '\n')) {
    if (in_hunk) {
      // The hunk-line signs are read before the file-level prefixes, so a
      // removed line that says `diff --git ...` is a removal, not a file.
      ASSIGN_OR_RETURN(bool stays, HunkLevel(line, files, added, removed));
      in_hunk = stays;
      if (stays) continue;
    }
    if (absl::StartsWith(line, "diff --git ")) {
      // The path is the line's last word, without its b/ prefix.
      std::string_view path = line.substr(line.rfind(' ') + 1);
      absl::ConsumePrefix(&path, "b/");
      files.push_back(FileDiff{.path = std::string(path)});
      continue;
    }
    if (line.starts_with("@@ ")) {
      RETURN_IF_ERROR(AppendHunk(line, files));
      in_hunk = true;
      added = 0;
      removed = 0;
      continue;
    }
    // The rest of the file-level lines (index, ---, +++, new and deleted file
    // mode, ...) name no line.
  }
  return files;
}

bool WeakensReport::Accepted() const {
  return !range_waivers.empty() ||
         absl::c_all_of(commits, [](const WeakensCommit &commit) {
           return commit.Accepted();
         });
}

absl::StatusOr<WeakensReport> CheckWeakens(CommandRunner &runner,
                                           const WeakensOptions &options) {
  if (options.first.empty() || options.last.empty()) {
    return InvalidArgumentErrorBuilder()
           << "the slice's commits must be named (Options::first and "
              "Options::last)";
  }
  WeakensReport report;
  ASSIGN_OR_RETURN(report.first,
                   Capture(runner, {"git", "rev-parse", "--verify",
                                    absl::StrCat(options.first, "^{commit}")}));
  ASSIGN_OR_RETURN(report.last,
                   Capture(runner, {"git", "rev-parse", "--verify",
                                    absl::StrCat(options.last, "^{commit}")}));
  ASSIGN_OR_RETURN(
      std::string listed,
      Capture(runner, {"git", "rev-list", "--reverse",
                       absl::StrCat(report.first, "..", report.last)}));
  std::vector<std::string> ids;
  ids.emplace_back(report.first);
  for (std::string_view id : absl::StrSplit(listed, '\n', absl::SkipEmpty())) {
    ids.emplace_back(id);
  }
  for (const std::string &id : ids) {
    ASSIGN_OR_RETURN(std::vector<WeakensFinding> findings,
                     CommitFindings(runner, id));
    if (id != report.first) {
      ASSIGN_OR_RETURN(findings,
                       DropAddedCases(runner, absl::StrCat(report.first, "^"),
                                      std::move(findings)));
    }
    if (findings.empty()) continue;
    ASSIGN_OR_RETURN(std::string message,
                     Capture(runner, {"git", "log", "-1", "--format=%B", id}));
    WeakensCommit commit;
    commit.id = id;
    commit.findings = std::move(findings);
    commit.waiver = WeakensWaiver(message);
    commit.misplaced_waiver =
        !commit.waiver.has_value() && HasLineStarting(message, "Weakens:");
    report.commits.push_back(std::move(commit));
  }
  // The gate judges the range as one (russ, 2026-12-12: "A full stack should
  // be tests-first, not each commit"): a trailer on any of its commits waives.
  if (!report.Accepted()) {
    for (const std::string &id : ids) {
      ASSIGN_OR_RETURN(
          std::string message,
          Capture(runner, {"git", "log", "-1", "--format=%B", id}));
      if (std::optional<std::string> waiver = WeakensWaiver(message)) {
        report.range_waivers.emplace_back(id, *std::move(waiver));
      }
    }
  }
  return report;
}

namespace {

// A re-wrapped hunk's texts are several lines, indented as one.
std::string Indented(std::string_view text) {
  return absl::StrReplaceAll(text, {{"\n", "\n      "}});
}

// The finding as the report prints it.
std::string FormatFinding(const WeakensFinding &finding) {
  switch (finding.kind) {
    case WeakensFindingKind::kDeletedTest:
      return absl::StrCat("  deleted test case: ", finding.name, " at ",
                          finding.file, ":", finding.line, "\n    - ",
                          finding.old_text, "\n");
    case WeakensFindingKind::kLoosened: {
      std::string text = absl::StrCat(
          "  loosened expectation at ", finding.file, ":", finding.line, ": ",
          finding.name, "\n    ", finding.rule, "\n");
      if (!finding.old_text.empty()) {
        absl::StrAppend(&text, "    - ", finding.old_text, "\n");
      }
      if (!finding.new_text.empty()) {
        absl::StrAppend(&text, "    + ", finding.new_text, "\n");
      }
      return text;
    }
    case WeakensFindingKind::kChangedValue:
      break;
  }
  return absl::StrCat("  changed expected value at ", finding.file, ":",
                      finding.line, "\n    - ", Indented(finding.old_text),
                      "\n    + ", Indented(finding.new_text), "\n");
}

// The most findings of loosened expectations the report prints for one file
// (a new list of thousands of entries is one decision, and a long report hides
// the others).
constexpr int kLoosenedShownPerFile = 20;

// The findings of a commit as the report prints them; of the loosened
// expectations of one file it prints the first few and counts the rest.
std::string FormatFindings(const std::vector<WeakensFinding> &findings) {
  std::string text;
  absl::btree_map<std::string, int> loosened;
  for (const WeakensFinding &finding : findings) {
    if (finding.kind == WeakensFindingKind::kLoosened &&
        ++loosened[finding.file] > kLoosenedShownPerFile) {
      continue;
    }
    absl::StrAppend(&text, FormatFinding(finding));
  }
  for (const auto &[file, count] : loosened) {
    if (count > kLoosenedShownPerFile) {
      absl::StrAppend(&text, "  ... and ", count - kLoosenedShownPerFile,
                      " more in ", file, "\n");
    }
  }
  return text;
}

}  // namespace

namespace {

// What a refused range is told: the refusal is the one place its author is
// sure to read (russ, 2026-12-17).
constexpr std::string_view kWeakensFix =
    "fix: if the test is weakened by mistake, restore the case or the value. "
    "If it is meant, add one line `Weakens: REASON` (the true reason) to the "
    "last paragraph of the message of the commit that does it, beside its "
    "other trailers. If nothing is weakened (the test got stricter, or the "
    "line is no expected value), the line is `Weakens: none: WHY`. Either "
    "way send the line to its judge: Main, or russ for a test under dcfs/. "
    "See docs/rules/process/test-weakening.md\n";

}  // namespace

std::string FormatWeakensReport(const WeakensReport &report) {
  std::string text = absl::StrCat(
      "weakens: ", report.Accepted() ? "ACCEPTED" : "REJECTED",
      "\nslice: ", ShortId(report.first), "..", ShortId(report.last), "\n");
  if (report.commits.empty()) {
    absl::StrAppend(&text, "no findings\n");
    return text;
  }
  for (const WeakensCommit &commit : report.commits) {
    absl::StrAppend(&text, "commit ", ShortId(commit.id), ":\n");
    absl::StrAppend(&text, FormatFindings(commit.findings));
    std::optional<std::string> waiver = commit.waiver;
    if (waiver.has_value()) {
      absl::StrAppend(&text, "  Weakens: ", *waiver, "\n");
    }
    if (commit.misplaced_waiver) {
      absl::StrAppend(&text,
                      "  its message has a `Weakens:` line that is not read: "
                      "only the last paragraph is, and the line needs a "
                      "reason; move it beside the other trailers\n");
    }
  }
  for (const auto &[id, reason] : report.range_waivers) {
    absl::StrAppend(&text, "Weakens (", ShortId(id), "): ", reason, "\n");
  }
  if (!report.Accepted()) absl::StrAppend(&text, kWeakensFix);
  return text;
}

}  // namespace dcfs
