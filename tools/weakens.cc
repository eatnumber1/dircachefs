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
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/fixed_array.h"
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
#include "bedrock/status.h"
#include "tools/command_runner.h"
#include "tools/test_label.h"
#include "tools/weakens_build.h"
#include "tools/weakens_input_keys.h"
#include "tools/weakens_lines.h"
#include "tools/weakens_lists.h"
#include "tools/weakens_rosters.h"
#include "tools/weakens_skips.h"
#include "tools/weakens_strict.h"
#include "tools/weakens_text.h"
#include "tools/weakens_waiver.h"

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
constexpr std::array<std::string_view, 5> kGtestPrefixes = {
    "TEST_F(", "TEST_P(", "TYPED_TEST_P(", "TYPED_TEST(", "TEST("};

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

// Whether `path` holds what a proof by crux checks: its harness, its ghosts
// and its stand-ins, with what those require of their callers. The programs
// beside them have tests of their own.
bool IsProofFile(std::string_view path) {
  static constexpr std::array<std::string_view, 4> kProofs = {
      "bedrock/proof/", "tools/kernel_proof/", "tools/parser_proof/",
      "tools/sqlite_proof/"};
  return absl::c_any_of(kProofs,
                        [path](std::string_view tree) {
                          return path.starts_with(tree);
                        }) &&
         (HasDirectory(path, "proof_only") || path.ends_with(".h") ||
          absl::StrContains(path, "/harness_") ||
          path == "tools/kernel_proof/credential_calls.cc");
}

// Whether `name` is a function that a proof checks with.
bool IsProofCheck(std::string_view name) {
  return name.starts_with("Check") || name == "check" || name == "Require" ||
         name == "CrucibleAssert" || name == "crucible_assert";
}

}  // namespace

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
  return IsBuildFile(path) || IsProofFile(path) ||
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

namespace {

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
      std::optional<std::string> name = NameAttribute(call);
      return name.has_value() ? name : macro;
    }
  }
  return std::nullopt;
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

bool IsPythonAssert(std::string_view name);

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
  if (lang == Lang::kCpp && text.substr(i).starts_with("/*")) {
    size_t close = text.find("*/", i + 2);
    return close == std::string_view::npos ? text.size() : close + 2;
  }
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

// Whether the change from the text `from` to `to` is a finding. When in
// doubt it is: it is free only for lines of calls (CallsFree) that change
// nothing but a literal argument. A line of only literals is judged by the
// statement it is in, which the statements read (StatementsOf), so one
// outside every statement is a finding.
bool IsLooser(std::string_view from, std::string_view to, Lang lang) {
  return IsLiteralLine(from) || !CallsFree(from, to, lang);
}

// The text of a line (past the literal it starts inside).
std::string_view TextOf(const PairLine &line) {
  std::string_view text = line.squeezed;
  text.remove_prefix(OpenLiteralEnd(text, line.closer));
  return text;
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
                                   std::vector<PairLine> &added, Lang lang) {
  std::string_view from = TextOf(old_line);
  std::optional<Partner> partner;
  for (size_t i = 0; i < added.size(); ++i) {
    const PairLine &new_line = added[i];
    if (new_line.paired || new_line.normalized != old_line.normalized ||
        new_line.squeezed == old_line.squeezed) {
      continue;
    }
    bool looser = IsLooser(from, TextOf(new_line), lang);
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
bool HunkIsLooser(const HunkSides &hunk, Lang lang) {
  std::string removed = Squeeze(hunk.removed);
  std::string added = Squeeze(hunk.added);
  std::string_view removed_text = removed;
  std::string_view added_text = added;
  removed_text.remove_prefix(
      OpenLiteralEnd(removed_text, hunk.removed.front().closer));
  added_text.remove_prefix(
      OpenLiteralEnd(added_text, hunk.added.front().closer));
  return IsLooser(removed_text, added_text, lang);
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
    std::optional<Partner> partner = PairChanged(old_line, added, lang);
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
        !HunkIsLooser(hunk, lang)) {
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

// The assertion statements of a test source, read whole from its contents
// instead of paired line by line from the diff (F1595): a statement is
// compared with the statements of the same function on the other side of the
// commit, so a removed assertion, a loosened one, one that moved to another
// function and one that stays as context while its case moves away are all
// seen, and a wrapped statement is one.

// The key of a statement outside every function.
constexpr std::string_view kFileScope = "<file>";

// What stands in a statement's text for the header of a `for` loop around it.
// A statement the loop is around on both sides is equal on both, whatever
// the header says (its table is judged by rows, AddRows); one the loop is
// newly around, or no longer around, differs: a loop may never run.
constexpr std::string_view kLoopMark = "for\1";

// An assertion statement of a file: its text (the blocks around it and the
// start of its line before it included) with the layout removed
// (LayoutText), the function it is in and its lines (counted from 1).
struct AssertionStatement {
  std::string function;
  std::string text;
  int first_line = 0;
  int last_line = 0;
};

// What a reader finds in a file: the statements, the keys of its functions
// and the keys of those that are test cases.
struct FileStatements {
  std::vector<AssertionStatement> statements;
  absl::flat_hash_set<std::string> functions;
  absl::flat_hash_map<std::string, std::string> tests;  // key to identity
};

// Whether `c` is part of a name.
bool IsWordChar(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// Whether `a` then `b` would read as one operator (`--`, `++`, `&&`, `||`)
// with no space between them.
bool IsDoubledOperator(char a, char b) {
  return a == b && absl::StrContains("+-&|", a);
}

// Whether `text[i]` is a backslash that ends its line: only whitespace
// follows it to the line's end.
bool EndsLine(std::string_view text, size_t i) {
  return text[i] == '\\' &&
         IsContinuation(text.substr(0, text.find('\n', i)), i);
}

// The text as its tokens: whitespace, comments and line continuations are
// gone, a literal is kept byte for byte, and a space stays only between two
// tokens that would read as one without it. Two texts that differ in layout
// only (a re-wrapped or re-indented call, a comment inside it) are equal.
std::string LayoutText(std::string_view text, Lang lang) {
  std::string out;
  for (size_t i = 0; i < text.size();) {
    if (EndsLine(text, i)) {
      ++i;
      continue;
    }
    size_t end = TokenEnd(text, i, lang);
    std::string_view token = text.substr(i, end - i);
    i = end;
    bool comment = lang == Lang::kCpp
                       ? token.starts_with("//") || token.starts_with("/*")
                       : token.starts_with('#');
    if (absl::ascii_isspace(static_cast<unsigned char>(token.front())) ||
        comment) {
      continue;
    }
    bool words =
        !out.empty() && IsWordChar(out.back()) && IsWordChar(token.front());
    bool operators =
        !out.empty() && IsDoubledOperator(out.back(), token.front());
    if (words || operators) out += ' ';
    absl::StrAppend(&out, token);
  }
  return out;
}

// The lines of a file by offset: line 1 starts at offset 0.
class LineIndex {
 public:
  explicit LineIndex(std::string_view text) : starts_({0}) {
    for (size_t at = text.find('\n'); at != std::string_view::npos;
         at = text.find('\n', at + 1)) {
      starts_.push_back(at + 1);
    }
  }

  int LineOf(size_t offset) const {
    return static_cast<int>(absl::c_upper_bound(starts_, offset) -
                            starts_.begin());
  }

 private:
  std::vector<size_t> starts_;
};

// The offset of the first character of `text` at or after `at` that is not
// whitespace.
size_t SkipSpace(std::string_view text, size_t at) {
  while (at < text.size() &&
         absl::ascii_isspace(static_cast<unsigned char>(text[at]))) {
    ++at;
  }
  return at;
}

// `stop`, moved back over the whitespace that ends the text before it, which
// is not all whitespace.
size_t TrimEnd(std::string_view text, size_t stop) {
  while (absl::ascii_isspace(static_cast<unsigned char>(text[stop - 1]))) {
    --stop;
  }
  return stop;
}

// Whether the name token `text[begin, end)` starts an assertion call: an
// EXPECT_ or ASSERT_ macro (or a Python assert method) followed by a
// parenthesis.
bool StartsAssertionCall(std::string_view text, size_t begin, size_t end) {
  size_t open = SkipSpace(text, end);
  return open < text.size() && text[open] == '(' &&
         IsAssertionName(text.substr(begin, end - begin));
}

// Whether `c` can start a name.
bool IsNameStart(char c) {
  return absl::ascii_isalpha(static_cast<unsigned char>(c)) || c == '_';
}

// The end of the C++ statement that starts at `from`: the semicolon outside
// every bracket (a chained `.WillOnce(...)` and a streamed message are
// inside it), or the bracket that closes the block the statement is in, or
// the end of the text.
size_t StatementEnd(std::string_view text, size_t from) {
  int depth = 0;
  for (size_t i = from; i < text.size();) {
    size_t end = TokenEnd(text, i, Lang::kCpp);
    if (end == i + 1) {
      char c = text[i];
      if (IsOpening(c)) ++depth;
      if (IsClosing(c) && depth-- == 0) return i;
      if (c == ';' && depth == 0) return i;
    }
    i = end;
  }
  return text.size();
}

// Whether the statement was dropped (LoopItems::Drop).
bool IsDropped(const AssertionStatement &statement) {
  return statement.function.empty();
}

// The statements AddRows made for the loop a scope is the body of: their
// range in the file's statements, and whether a statement was read in it. In a
// helper function a loop with no assertion in it has nothing to weaken, so
// its header and rows are dropped when it closes (Drop). In a test case they
// are kept (keep): the loop may call a helper that asserts.
struct LoopItems {
  size_t first = 0;
  size_t count = 0;
  bool used = false;
  bool keep = false;

  void Drop(FileStatements &result) const {
    if (count == 0 || used || keep) return;
    for (size_t k = first; k < first + count; ++k) {
      result.statements[k].function.clear();
    }
  }
};

// A scope the scan of a C++ file is inside.
struct Scope {
  enum class Kind { kContainer, kFunction, kOther };
  Kind kind = Kind::kOther;
  // A container's name, a function's key, or (inside a function) the text
  // of the header of the block: its guard.
  std::string name = {};
  LoopItems loop = {};  // the loop it is the body of, if it is
};

// The first word after `keyword`, which `header` starts with, or empty.
std::string WordAfter(std::string_view header, std::string_view keyword) {
  header.remove_prefix(keyword.size());
  header = absl::StripLeadingAsciiWhitespace(header);
  size_t end = 0;
  while (end < header.size() && IsWordChar(header[end])) ++end;
  return std::string(header.substr(0, end));
}

// Whether `header` starts with the word `keyword` (the header ends where
// its brace was, so a header that is the word alone is one too).
bool StartsWithWord(std::string_view header, std::string_view keyword) {
  return absl::StartsWith(absl::StrCat(header, " "),
                          absl::StrCat(keyword, " "));
}

// The header without a leading `template<...>`: what follows its first `>`
// (a header it does not close is left whole: npos + 1 is 0).
std::string_view WithoutTemplate(std::string_view header) {
  if (header.starts_with("template<")) {
    header.remove_prefix(header.find('>') + 1);
  }
  return header;
}

// The key of the function whose header is `header`: the name before its
// first parenthesis, qualified by the classes it is in; empty when the
// header is none (no parenthesis, or an `=` before it).
std::string FunctionKey(std::string_view header,
                        const std::vector<Scope> &scopes) {
  size_t paren = header.find('(');
  if (paren == std::string_view::npos ||
      absl::StrContains(header.substr(0, paren), '=')) {
    return "";
  }
  size_t begin = paren;
  while (begin > 0 && (IsWordChar(header[begin - 1]) ||
                       header[begin - 1] == ':' || header[begin - 1] == '~')) {
    --begin;
  }
  if (begin == paren) return "";
  std::string key;
  for (const Scope &scope : scopes) {
    if (!scope.name.empty()) absl::StrAppend(&key, scope.name, "::");
  }
  absl::StrAppend(&key, header.substr(begin, paren - begin));
  return key;
}

// The scope that a brace opens after `header` (LayoutText of the text since
// the last semicolon or brace), when the brace is not inside a function:
// a namespace, a class or struct (named), a test case (TEST and its kin,
// named suite.case) or a function (FunctionKey), else some other brace (an
// enum, an initializer, a lambda assigned at file scope).
Scope ScopeOf(std::string_view header, const std::vector<Scope> &scopes) {
  if (std::optional<std::string> identity = GtestCase(header)) {
    return {.kind = Scope::Kind::kFunction, .name = *std::move(identity)};
  }
  header = WithoutTemplate(header);
  if (StartsWithWord(header, "namespace") ||
      header.starts_with("inline namespace") ||
      header.starts_with("extern\"")) {
    return {.kind = Scope::Kind::kContainer};
  }
  for (std::string_view keyword : {"class", "struct", "union"}) {
    if (StartsWithWord(header, keyword) && !absl::StrContains(header, '(')) {
      return {.kind = Scope::Kind::kContainer,
              .name = WordAfter(header, keyword)};
    }
  }
  std::string key = FunctionKey(header, scopes);
  if (key.empty()) return {};
  return {.kind = Scope::Kind::kFunction, .name = std::move(key)};
}

// The end of the preprocessor directive that starts at `text[at]`: its line,
// and the lines a backslash continues.
size_t DirectiveEnd(std::string_view text, size_t at) {
  size_t end = text.find('\n', at);
  while (end != std::string_view::npos && text[end - 1] == '\\') {
    end = text.find('\n', end + 1);
  }
  return end == std::string_view::npos ? text.size() : end;
}

// The container a loop header iterates, as written (a range-for's after its
// colon, a Python `for`'s after its `in`), or empty; `header` is LayoutText
// of the header, `for(...)` or `for x in ...:`.
std::string_view LoopContainer(std::string_view header, Lang lang) {
  bool cpp = lang == Lang::kCpp;
  int depth = 0;
  for (size_t i = cpp ? std::string_view("for(").size() : 0;
       i < header.size();) {
    size_t end = TokenEnd(header, i, lang);
    std::string_view token = header.substr(i, end - i);
    bool single = end == i + 1;
    if (single && IsOpening(header[i])) ++depth;
    if (single && IsClosing(header[i])) --depth;
    bool colon =
        cpp && token == ":" && header[i + 1] != ':' && header[i - 1] != ':';
    if (depth == 0 && (colon || (!cpp && token == "in"))) {
      header.remove_prefix(end);
      header.remove_suffix(1);  // the header's `)` or `:`
      return header;
    }
    i = end;
  }
  return "";
}

// The top-level elements of `text`: what lies between the commas that are in
// no bracket and no literal; empty ones (a trailing comma) are left out.
std::vector<std::string> SplitTopLevel(std::string_view text) {
  std::vector<std::string> parts;
  int depth = 0;
  size_t begin = 0;
  for (size_t i = 0; i < text.size();) {
    size_t end = TokenEnd(text, i, Lang::kCpp);
    bool single = end == i + 1;
    if (single && IsOpening(text[i])) ++depth;
    if (single && IsClosing(text[i])) --depth;
    if (single && depth == 0 && text[i] == ',') {
      parts.emplace_back(text.substr(begin, i - begin));
      begin = i + 1;
    }
    i = end;
  }
  parts.emplace_back(text.substr(begin));
  std::erase_if(parts, [](const std::string &part) { return part.empty(); });
  return parts;
}

// The rows of a table written in place (`{1, 2}`, `["a", "b"]`, `("a",)`):
// its top-level elements; none for any other container.
std::vector<std::string> TableRows(std::string_view container) {
  if (container.empty() || !IsOpening(container.front()) ||
      BracketEnd(container, 0, Lang::kCpp) != container.size()) {
    return {};
  }
  return SplitTopLevel(container.substr(1, container.size() - 2));
}

// The position of a streamed message (`<<` outside every bracket) in the
// statement `text[from, stop)`, or `stop`.
size_t StreamStart(std::string_view text, size_t from, size_t stop) {
  int depth = 0;
  for (size_t i = from; i < stop;) {
    size_t end = TokenEnd(text, i, Lang::kCpp);
    bool single = end == i + 1;
    if (single && IsOpening(text[i])) ++depth;
    if (single && IsClosing(text[i])) --depth;
    if (single && depth == 0 && text.substr(i, 2) == "<<") return i;
    i = end;
  }
  return stop;
}

// Whether the bracket at `container[i]` opens an inline list (`[`, `{`) and
// not a subscript or an initializer's call: nothing joins it to a name or a
// closing bracket before it.
bool OpensList(std::string_view container, size_t i) {
  if (container[i] != '[' && container[i] != '{' && container[i] != '(') {
    return false;
  }
  if (i == 0) return true;
  char before = container[i - 1];
  return !IsWordChar(before) && before != ')' && before != ']';
}

// The loop header `header` with the elements of the inline lists in its
// container left out (`{1, 2}` is `{\1}`): two headers that differ in
// nothing else are equal.
std::string MaskedHeader(std::string_view header, Lang lang) {
  std::string_view container = LoopContainer(header, lang);
  if (container.empty()) return std::string(header);
  size_t offset = static_cast<size_t>(container.data() - header.data());
  std::string masked(header.substr(0, offset));
  for (size_t i = 0; i < container.size();) {
    size_t end = TokenEnd(container, i, lang);
    if (end == i + 1 && OpensList(container, i)) {
      end = BracketEnd(container, i, lang);
      absl::StrAppend(&masked, container.substr(i, 1), "\1",
                      container.substr(end - 1, 1));
    } else if (end == i + 1 && container[i] == '(') {
      end = BracketEnd(container, i, lang);
      absl::StrAppend(&masked, container.substr(i, end - i));
    } else {
      absl::StrAppend(&masked, container.substr(i, end - i));
    }
    i = end;
  }
  return absl::StrCat(masked, header.substr(offset + container.size()));
}

// The loop header `header` as statements of `function`, which a change of it
// loses, and its table's rows (the text of each is marked so that it equals
// no assertion statement): the header's own, its inline lists' elements left
// out, so that a changed header is one finding, and each row, so that a row
// lost is a finding and a row gained is none.
void AddRows(std::string_view header, Lang lang, const std::string &function,
             int first_line, int last_line, FileStatements &result) {
  result.statements.push_back(
      {.function = function,
       .text = absl::StrCat("\3", MaskedHeader(header, lang)),
       .first_line = first_line,
       .last_line = last_line});
  for (const std::string &row : TableRows(LoopContainer(header, lang))) {
    result.statements.push_back({.function = function,
                                 .text = absl::StrCat("\1", row),
                                 .first_line = first_line,
                                 .last_line = last_line});
  }
}

// The names in `text`, a macro's parameter list.
std::vector<std::string> Words(std::string_view text) {
  std::vector<std::string> words;
  for (size_t i = 0; i < text.size();) {
    size_t end = TokenEnd(text, i, Lang::kCpp);
    if (IsNameStart(text[i])) words.emplace_back(text.substr(i, end - i));
    i = end;
  }
  return words;
}

// Whether `word` is a keyword that a parenthesis follows with no call.
bool IsControlWord(std::string_view word) {
  static constexpr std::array<std::string_view, 8> kWords = {
      "if",     "while",  "for",     "switch",
      "return", "sizeof", "alignof", "decltype"};
  return absl::c_linear_search(kWords, word);
}

// Whether `text` (the body of a macro) calls anything that is no assertion:
// a name followed by a parenthesis, outside the arguments of an assertion
// (which are judged as statements) and but for the macro's own parameters
// (`name(...)` is a declarator or a call of an argument). When in doubt it
// does.
bool CallsMacro(std::string_view text,
                const std::vector<std::string> &parameters) {
  for (size_t i = 0; i < text.size();) {
    size_t end = TokenEnd(text, i, Lang::kCpp);
    std::string_view token = text.substr(i, end - i);
    bool name = IsNameStart(text[i]) && text.substr(end, 1) == "(" &&
                !IsControlWord(token);
    if (name && absl::c_linear_search(parameters, token)) name = false;
    if (name && !IsAssertionName(token)) return true;
    i = name ? BracketEnd(text, end, Lang::kCpp) : end;
  }
  return false;
}

// Reads the statements of a C++ file. The brace walk tells functions (test
// cases by their gtest name, others qualified by the classes around them)
// from namespaces, classes and other braces; a function is the outermost
// one. A statement is an EXPECT_ or ASSERT_ call to its semicolon, with what
// precedes it since the last semicolon or brace (`if (y)`) and the headers of
// the blocks it is in: a condition put around it changes its text. One
// nested in another (a mock action) is part of the outer. A `for` header is
// the mark of a loop (kLoopMark) in the text, its table's rows statements of
// their own (AddRows). A directive is read for its condition (a guard) and,
// when it defines a macro, for the statements of its body.
class CppReader {
 public:
  // `is_proof`: the file is a proof's (IsProofFile).
  CppReader(std::string_view text, bool is_proof)
      : text_(text), lines_(text), is_proof_(is_proof) {}

  FileStatements Read() {
    size_t i = 0;
    for (;;) {
      if (i >= limit_) {
        if (!outer_) break;
        Outer outer = *std::move(outer_);
        outer_.reset();
        i = LeaveDefine(std::move(outer));
        continue;
      }
      if (text_[i] == '#' && !outer_) {
        i = Directive(i);
        continue;
      }
      size_t end = TokenEnd(Text(), i, Lang::kCpp);
      if (IsNameStart(text_[i])) {
        if (StartsStatement(i, end)) end = ReadStatement(i, end);
      } else if (end == i + 1) {
        Punctuation(i);
      }
      i = end;
    }
    std::erase_if(result_.statements, IsDropped);
    return std::move(result_);
  }

 private:
  // The scan of the file, put aside while a macro's body is read.
  struct Outer {
    std::vector<Scope> scopes;
    std::optional<size_t> function_scope;
    int parens = 0;
    size_t limit = 0;
    std::string closed_guard;
    size_t resume = 0;  // where the directive that defines the macro ends
  };

  bool InFunction() const { return function_scope_.has_value(); }

  // Whether the name `text_[begin, end)` starts an assertion call. Outside a
  // function, the name of a proof's check is its declaration.
  bool StartsStatement(size_t begin, size_t end) const {
    if (StartsAssertionCall(Text(), begin, end)) return true;
    return is_proof_ && InFunction() &&
           Text().substr(SkipSpace(Text(), end), 1) == "(" &&
           IsProofCheck(Text().substr(begin, end - begin));
  }

  // The text the scan is in: all of the file, or one macro's definition.
  std::string_view Text() const { return text_.substr(0, limit_); }

  // The preprocessor directive at `at`: the offset after it (and after the
  // text an `#if 0` leaves out, up to its `#else`, `#elif` or `#endif`,
  // which is read as a directive in its turn), where the text since the
  // last semicolon or brace starts afresh. The conditions of the `#if`
  // blocks around a statement are part of its text, as block headers are:
  // every branch carries the conditions it negates, like an `else`.
  // A `#define` body is read as the statements of a function named after the
  // macro: the offset is where its body starts.
  size_t Directive(size_t at) {
    size_t end = DirectiveEnd(text_, at);
    std::string line = LayoutText(text_.substr(at, end - at), Lang::kCpp);
    std::string_view rest = line;
    absl::ConsumePrefix(&rest, "#");
    std::string word = ConsumeName(rest);
    size_t next = end;
    if (word == "if" || word == "ifdef" || word == "ifndef") {
      conditions_.push_back(line);
    } else if (!conditions_.empty() && (word == "elif" || word == "else")) {
      absl::StrAppend(&conditions_.back(), "!", line);
    } else if (!conditions_.empty() && word == "endif") {
      conditions_.pop_back();
    } else if (word == "define") {
      next = EnterDefine(at, end);
    }
    if (line == "#if 0") next = SkipDeadBranch(end);
    header_ = next;
    return next;
  }

  // The macro `#define NAME(PARAMETERS) BODY` that spans `text_[at, end)`:
  // the scan is put aside and starts in the body, in a scope of its own, a
  // function `#define NAME`; where the body starts (`end` when the macro has
  // no name).
  size_t EnterDefine(size_t at, size_t end) {
    constexpr std::string_view kDefine = "define";
    std::string_view directive = text_.substr(0, end);
    size_t name_begin =
        SkipSpace(directive, directive.find(kDefine, at) + kDefine.size());
    size_t name_end = NameEnd(directive, name_begin);
    if (name_end == name_begin) return end;
    size_t body = name_end;
    std::vector<std::string> parameters;
    if (text_.substr(body, 1) == "(") {
      body = BracketEnd(directive, body, Lang::kCpp);
      parameters = Words(text_.substr(name_end, body - name_end));
    }
    std::string name = absl::StrCat(
        "#define ", text_.substr(name_begin, name_end - name_begin));
    outer_ = Outer{
        .scopes = std::exchange(
            scopes_, {Scope{.kind = Scope::Kind::kFunction, .name = name}}),
        .function_scope = std::exchange(function_scope_, 0),
        .parens = std::exchange(parens_, 0),
        .limit = std::exchange(limit_, end),
        .closed_guard = std::exchange(closed_guard_, ""),
        .resume = end};
    if (CallsMacro(LayoutText(text_.substr(body, end - body), Lang::kCpp),
                   parameters)) {
      // What a macro of macros wraps is not read: its body is judged whole.
      result_.statements.push_back(
          {.function = name,
           .text = absl::StrCat(
               "\4", LayoutText(text_.substr(body, end - body), Lang::kCpp)),
           .first_line = lines_.LineOf(at),
           .last_line = lines_.LineOf(end - 1)});
    }
    result_.functions.insert(std::move(name));
    return body;
  }

  // Puts the scan of the file `outer` back at the end of a macro's body;
  // where it goes on.
  size_t LeaveDefine(Outer outer) {
    scopes_ = std::move(outer.scopes);
    function_scope_ = outer.function_scope;
    parens_ = outer.parens;
    limit_ = outer.limit;
    closed_guard_ = std::move(outer.closed_guard);
    header_ = outer.resume;
    return outer.resume;
  }

  // The start of the line of the `#else`, `#elif` or `#endif` that closes the
  // dead branch of an `#if 0` whose line ends at `from`.
  size_t SkipDeadBranch(size_t from) const {
    int depth = 1;
    size_t line_end = from;
    while (line_end < text_.size()) {
      size_t begin = line_end + 1;
      line_end = std::min(text_.find('\n', begin), text_.size());
      std::string_view line = absl::StripLeadingAsciiWhitespace(
          text_.substr(begin, line_end - begin));
      if (!absl::ConsumePrefix(&line, "#")) continue;
      line = absl::StripLeadingAsciiWhitespace(line);
      std::string word = ConsumeName(line);
      if (word.starts_with("if")) ++depth;
      if (word == "endif") --depth;
      bool branch = depth == 1 && (word == "else" || word == "elif");
      if (depth == 0 || branch) return begin;
    }
    return text_.size();
  }

  // `text` (LayoutText of the text from `header_` to `stop`, inside a
  // function) with the header of each loop outside every bracket replaced by
  // the mark of a loop, and the rows of the loops' tables recorded as
  // statements of the function.
  std::string MaskLoops(std::string_view text, size_t stop,
                        const std::string &function) {
    std::string masked;
    int depth = 0;
    for (size_t i = 0; i < text.size();) {
      size_t end = TokenEnd(text, i, Lang::kCpp);
      std::string_view token = text.substr(i, end - i);
      if (end == i + 1 && IsOpening(text[i])) ++depth;
      if (end == i + 1 && IsClosing(text[i])) --depth;
      if (depth == 0 && token == "for") {
        end = BracketEnd(text, end, Lang::kCpp);
        AddRows(text.substr(i, end - i), Lang::kCpp, function,
                lines_.LineOf(SkipSpace(text_, header_)), lines_.LineOf(stop),
                result_);
        token = kLoopMark;
      }
      absl::StrAppend(&masked, token);
      i = end;
    }
    return masked;
  }

  // The statement whose name is `text_[begin, name_end)`; the offset after
  // it (its semicolon, which the walk reads next).
  size_t ReadStatement(size_t begin, size_t name_end) {
    size_t last = StatementEnd(Text(), name_end);
    size_t stop = TrimEnd(text_, last);
    size_t text_stop = TrimEnd(text_, StreamStart(text_, name_end, stop));
    std::string function(kFileScope);
    std::vector<std::string> parts = conditions_;
    if (function_scope_.has_value()) {
      function = scopes_[*function_scope_].name;
      for (size_t k = *function_scope_ + 1; k < scopes_.size(); ++k) {
        if (!scopes_[k].name.empty()) parts.push_back(scopes_[k].name);
      }
    }
    std::string text =
        LayoutText(text_.substr(header_, text_stop - header_), Lang::kCpp);
    parts.push_back(InFunction() ? MaskLoops(text, stop - 1, function)
                                 : std::move(text));
    result_.statements.push_back({.function = std::move(function),
                                  .text = absl::StrJoin(parts, "{"),
                                  .first_line = lines_.LineOf(begin),
                                  .last_line = lines_.LineOf(stop - 1)});
    for (Scope &scope : scopes_) scope.loop.used = true;
    statement_read_ = true;
    return last;
  }

  // Whether the scan is inside a test case.
  bool InTestCase() const {
    return function_scope_.has_value() &&
           result_.tests.contains(scopes_[*function_scope_].name);
  }

  void Punctuation(size_t at) {
    char c = text_[at];
    if (c == '(' || c == ')') {
      CountParen(c);
    } else if (parens_ == 0) {
      if (c == '{') OpenBrace(at);
      if (c == '}') CloseBrace(at);
      if (c == ';') {
        if (function_scope_.has_value() && !statement_read_ && InTestCase()) {
          // A braceless loop's body is no assertion: its header is read here.
          MaskLoops(LayoutText(text_.substr(header_, at - header_), Lang::kCpp),
                    at, scopes_[*function_scope_].name);
        }
        statement_read_ = false;
        header_ = at + 1;
        closed_guard_.clear();
      }
    }
  }

  // The parentheses open: a brace inside them is part of a default argument
  // or a loop's table, no scope.
  void CountParen(char c) {
    if (c == '(') {
      ++parens_;
    } else if (parens_ > 0) {
      --parens_;
    }
  }

  // The guard of a block in a function whose header is `head`: an `else`
  // carries the guard of the block before it, so the condition it negates
  // is part of the statements in it.
  std::string GuardOf(const std::string &head) {
    std::string guard = head.starts_with("else") && !closed_guard_.empty()
                            ? absl::StrCat(closed_guard_, "!", head)
                            : head;
    closed_guard_.clear();
    return guard;
  }

  void OpenBrace(size_t at) {
    std::string head =
        LayoutText(text_.substr(header_, at - header_), Lang::kCpp);
    size_t items = result_.statements.size();
    if (function_scope_) {
      head = MaskLoops(head, at, scopes_[*function_scope_].name);
    }
    Scope scope =
        InFunction() ? Scope{.name = GuardOf(head)} : ScopeOf(head, scopes_);
    scope.loop = {.first = items,
                  .count = result_.statements.size() - items,
                  .keep = InTestCase()};
    if (scope.kind == Scope::Kind::kFunction) {
      function_scope_ = scopes_.size();
      result_.functions.insert(scope.name);
      if (GtestCase(head)) result_.tests[scope.name] = scope.name;
    }
    scopes_.push_back(std::move(scope));
    statement_read_ = false;
    header_ = at + 1;
  }

  void CloseBrace(size_t at) {
    if (!scopes_.empty()) {
      bool function = function_scope_ == scopes_.size() - 1;
      if (function) function_scope_.reset();
      closed_guard_ = function ? "" : scopes_.back().name;
      scopes_.back().loop.Drop(result_);
      scopes_.pop_back();
    }
    statement_read_ = false;
    header_ = at + 1;
  }

  std::string_view text_;
  LineIndex lines_;
  bool is_proof_ = false;
  FileStatements result_;
  std::vector<Scope> scopes_;
  std::optional<size_t> function_scope_;  // the outermost function's index
  int parens_ = 0;                        // open parentheses
  bool statement_read_ = false;  // an assertion was read since the last ;
  size_t header_ = 0;            // where the text since the last ; { } starts
  std::string closed_guard_;     // the guard of the block closed just now
  // The conditions of the open `#if` blocks, each with those of the branches
  // before the one the scan is in.
  std::vector<std::string> conditions_;
  size_t limit_ = text_.size();  // where the text the scan reads ends
  std::optional<Outer> outer_;   // set inside a macro's body
};

// A scope the scan of a Python file is inside: the indentation of its
// header line, and what it is.
struct PythonScope {
  size_t indent = 0;
  std::string name = {};   // a class's name or a function's key; empty: another
  std::string guard = {};  // a block's opening line (`if x:`), else empty
  LoopItems loop = {};     // the loop it is the body of, if it is
};

// The word that starts at `text[at]` after spaces and tabs, and where it
// ends.
std::pair<std::string, size_t> WordAt(std::string_view text, size_t at) {
  at = SkipSpace(text, at);
  size_t end = NameEnd(text, at);
  return {std::string(text.substr(at, end - at)), end};
}

// Reads the statements of a Python file: a call of an assert method (the
// call to its closing parenthesis, so `with self.assertRaises(E):` is one)
// and a bare `assert` (to the end of its logical line). A function is the
// outermost `def`, keyed by its name qualified by the classes around it, so
// a nested function belongs to its outer one; a test case is one named
// test_*. As in C++, a statement's text holds the opening lines of the
// blocks around it and the start of its line.
class PythonReader {
 public:
  explicit PythonReader(std::string_view text) : text_(text), lines_(text) {}

  FileStatements Read() {
    for (size_t i = 0; i < text_.size();) {
      char c = text_[i];
      if (c == '\n') {
        EndOfLine(i);
        line_start_ = ++i;
      } else if (absl::ascii_isspace(static_cast<unsigned char>(c))) {
        ++i;
      } else if (EndsLine(text_, i)) {
        continued_ = true;
        ++i;
      } else {
        i = ReadToken(i);
      }
    }
    if (bare_) Record(*bare_, text_.size(), true);
    for (const PythonScope &scope : scopes_) scope.loop.Drop(result_);
    std::erase_if(result_.statements, IsDropped);
    return std::move(result_);
  }

 private:
  // The token at `at`, read; where the next one starts.
  size_t ReadToken(size_t at) {
    bool first = new_line_;
    new_line_ = false;
    size_t end = TokenEnd(text_, at, Lang::kHash);
    char c = text_[at];
    if (c == '#') return end;
    if (first) StartLogicalLine(at);
    std::string_view token = text_.substr(at, end - at);
    if (first && token == "assert") bare_ = at;
    if (!bare_ && IsPythonAssert(token) &&
        StartsAssertionCall(text_, at, end)) {
      size_t close = BracketEnd(text_, SkipSpace(text_, end), Lang::kHash);
      Record(at, close, false);
      return close;
    }
    if (end == at + 1 && IsOpening(c)) ++depth_;
    if (end == at + 1 && IsClosing(c)) depth_ = std::max(0, depth_ - 1);
    return end;
  }

  // A newline at `at`: it ends the logical line unless a bracket or a
  // backslash goes on.
  void EndOfLine(size_t at) {
    if (depth_ == 0 && !continued_) {
      new_line_ = true;
      if (bare_) {
        Record(*bare_, at, true);
        bare_.reset();
      }
      OpenBlock(at);
      code_line_ = scopes_opened_ = false;
    }
    continued_ = false;
  }

  // A logical line that ends with a colon opens a block, whose opening line
  // guards the statements in it (a def or class opens a scope of its own).
  void OpenBlock(size_t at) {
    if (!code_line_ || scopes_opened_) return;
    std::string line =
        LayoutText(text_.substr(logical_, at - logical_), Lang::kHash);
    if (!line.ends_with(':')) return;
    PythonScope scope = {.indent = indent_};
    if (line.starts_with("for ")) {
      // A loop's header is the mark of a guard: its table is judged.
      size_t items = result_.statements.size();
      AddRows(line, Lang::kHash, Function(), lines_.LineOf(logical_),
              lines_.LineOf(at), result_);
      scope.guard = kLoopMark;
      scope.loop = {.first = items,
                    .count = result_.statements.size() - items,
                    .keep = result_.tests.contains(Function())};
    } else if ((line.starts_with("else") || line.starts_with("elif")) &&
               !sibling_.empty()) {
      scope.guard = absl::StrCat(sibling_, "!", line);
    } else {
      scope.guard = std::move(line);
    }
    scopes_.push_back(std::move(scope));
  }

  // The first token of a logical line, at `at`: the scopes it closes, and
  // the scope it opens when it is a def or a class.
  void StartLogicalLine(size_t at) {
    indent_ = at - line_start_;
    logical_ = at;
    sibling_.clear();
    code_line_ = true;
    while (!scopes_.empty() && scopes_.back().indent >= indent_) {
      if (function_scope_ == scopes_.size() - 1) function_scope_.reset();
      if (scopes_.back().indent == indent_) sibling_ = scopes_.back().guard;
      scopes_.back().loop.Drop(result_);
      scopes_.pop_back();
    }
    auto [word, word_end] = WordAt(text_, at);
    if (word == "async") {
      std::tie(word, word_end) = WordAt(text_, word_end);
    }
    if (word != "def" && word != "class") return;
    std::string name = WordAt(text_, word_end).first;
    PythonScope scope = {.indent = indent_};
    if (word == "class") {
      scope.name = name;
    } else if (!function_scope_) {
      scope.name = Qualified(name);
      function_scope_ = scopes_.size();
      result_.functions.insert(scope.name);
      if (name.starts_with("test_")) {
        result_.tests[scope.name] = std::move(name);
      }
    }
    scopes_.push_back(std::move(scope));
    scopes_opened_ = true;
  }

  // The name of a function qualified by the classes it is in.
  std::string Qualified(const std::string &name) const {
    std::string key;
    for (const PythonScope &outer : scopes_) {
      if (!outer.name.empty()) absl::StrAppend(&key, outer.name, ".");
    }
    return absl::StrCat(key, name);
  }

  // The key of the function the scan is in.
  std::string Function() const {
    return function_scope_ ? scopes_[*function_scope_].name
                           : std::string(kFileScope);
  }

  // The statement `text_[begin, stop)`, a bare assert when `bare`.
  void Record(size_t begin, size_t stop, bool bare) {
    stop = TrimEnd(text_, stop);
    std::vector<std::string> parts;
    for (const PythonScope &scope : scopes_) {
      if (!scope.guard.empty()) parts.push_back(scope.guard);
    }
    parts.push_back(absl::StrCat(
        bare ? "\2" : "",
        LayoutText(text_.substr(logical_, stop - logical_), Lang::kHash)));
    result_.statements.push_back({.function = Function(),
                                  .text = absl::StrJoin(parts, ":"),
                                  .first_line = lines_.LineOf(begin),
                                  .last_line = lines_.LineOf(stop - 1)});
    for (PythonScope &scope : scopes_) scope.loop.used = true;
  }

  std::string_view text_;
  LineIndex lines_;
  FileStatements result_;
  std::vector<PythonScope> scopes_;
  std::optional<size_t> function_scope_;
  int depth_ = 0;               // open brackets
  bool new_line_ = true;        // no token yet on this logical line
  bool continued_ = false;      // a backslash ends the physical line
  bool scopes_opened_ = false;  // this logical line is a def or class
  bool code_line_ = false;      // this logical line has code
  size_t line_start_ = 0;       // where the physical line starts
  size_t logical_ = 0;          // where the logical line starts
  size_t indent_ = 0;           // its indentation
  std::optional<size_t> bare_;  // the start of a bare assert in this line
  std::string sibling_;         // the guard of the block this line follows
};

// The statements of the file `path` whose contents are `contents`; none
// when the file's language has no reader (shell, Starlark, data files).
FileStatements ReadStatements(std::string_view path,
                              std::string_view contents) {
  if (path.ends_with(".py")) return PythonReader(contents).Read();
  if (LangOf(path) == Lang::kCpp) {
    return CppReader(contents, IsProofFile(path)).Read();
  }
  return {};
}

// Whether `text` is a simple operand: names joined by `.`, `->` and `::`,
// with call and subscript brackets, so that `.ok()` appended to it applies
// to all of it.
bool IsPostfixExpression(std::string_view text) {
  for (size_t i = 0; i < text.size();) {
    char c = text[i];
    if (IsWordChar(c) || c == '.' || c == ':') {
      ++i;
    } else if (text.substr(i).starts_with("->")) {
      i += std::string_view("->").size();
    } else if (c == '(' || c == '[') {
      i = BracketEnd(text, i, Lang::kCpp);
    } else {
      return false;
    }
  }
  return !text.empty();
}

// The argument of the matcher call `name(...)` that is all of `text`, or
// none: `Eq(5)` is 5 for `Eq`.
std::optional<std::string> MatcherArgument(std::string_view text,
                                           std::string_view name) {
  if (!absl::ConsumePrefix(&text, name) || !text.starts_with('(') ||
      BracketEnd(text, 0, Lang::kCpp) != text.size()) {
    return std::nullopt;
  }
  return std::string(text.substr(1, text.size() - 2));
}

// The assertion as its equivalents write it alike, in both directions:
// ASSERT_X is EXPECT_X, EXPECT_EQ(a, b) is EXPECT_THAT(a, Eq(b)),
// EXPECT_STREQ(a, b) is EXPECT_THAT(a, StrEq(b)) and EXPECT_THAT(x, IsOk())
// is EXPECT_TRUE(x.ok()) (which then swaps with EXPECT_FALSE alike). The text
// is unchanged when it is none of these.
std::string CanonicalAssertion(std::string_view text, Lang lang) {
  std::optional<Call> call = ParseCall(text, lang);
  if (!call || call->close == std::string_view::npos) {
    return std::string(text);
  }
  std::string_view written =
      text.substr(call->name, call->name_end - call->name);
  std::string name(written);
  if (absl::ConsumePrefix(&written, "ASSERT_")) {
    name = absl::StrCat("EXPECT_", written);
  }
  std::vector<std::string> args;
  for (auto [begin, end] : call->args) {
    args.emplace_back(
        absl::StripAsciiWhitespace(text.substr(begin, end - begin)));
  }
  if (name == "EXPECT_THAT" && args.size() == 2) {
    if (std::optional<std::string> inner = MatcherArgument(args[1], "Eq")) {
      name = "EXPECT_EQ";
      args[1] = *std::move(inner);
    } else if (std::optional<std::string> str =
                   MatcherArgument(args[1], "StrEq")) {
      name = "EXPECT_STREQ";
      args[1] = *std::move(str);
    } else if (args[1] == "IsOk()" && IsPostfixExpression(args[0])) {
      name = "EXPECT_TRUE";
      args = {absl::StrCat(args[0], ".ok()")};
    }
  }
  return absl::StrCat(text.substr(0, call->name), name, "(",
                      absl::StrJoin(args, ","), ")",
                      text.substr(call->close + 1));
}

// What two statements must share to be free of each other: their canonical
// text with the all-literal arguments of an EQ or STREQ call masked, or
// (when the kind has no such rule) the canonical text itself.
// Whether `token` is a Python word that makes an assert more than one
// comparison (or none).
bool IsBooleanWord(std::string_view token) {
  return absl::c_linear_search(
      std::initializer_list<std::string_view>{"and", "or", "not", "if", "else",
                                              "in", "is", "lambda"},
      token);
}

// Where the expression of a bare assert has its `==` and where its message
// starts, and whether it is a plain equality: one `==` outside every
// bracket and no other comparison or boolean word there.
struct BareAssertParts {
  size_t equality = std::string_view::npos;
  size_t comma = 0;
  bool plain = true;
};

// Notes the `=` at `expr[at]`: it is the one `==` of a plain equality or
// the assert is no plain equality.
void NoteEquality(std::string_view expr, size_t at, BareAssertParts &parts) {
  bool second = parts.equality != std::string_view::npos;
  if (second || expr.substr(at, 2) != "==") parts.plain = false;
  parts.equality = at;
}

// Notes the token at `expr[at]`, at bracket depth `depth` (which it
// updates); where the next token starts.
size_t ScanBareToken(std::string_view expr, size_t at, int &depth,
                     BareAssertParts &parts) {
  size_t end = TokenEnd(expr, at, Lang::kHash);
  std::string_view token = expr.substr(at, end - at);
  char c = expr[at];
  if (end == at + 1 && IsOpening(c)) ++depth;
  if (end == at + 1 && IsClosing(c)) --depth;
  if (depth != 0) return end;
  if (c == ',') parts.comma = at;
  if (absl::StrContains("<>!", c) || IsBooleanWord(token)) parts.plain = false;
  if (token != "=") return end;
  NoteEquality(expr, at, parts);
  return at + 2;
}

BareAssertParts ScanBareAssert(std::string_view expr) {
  BareAssertParts parts{.comma = expr.size()};
  int depth = 0;
  for (size_t i = 0; i < expr.size() && parts.comma == expr.size();) {
    i = ScanBareToken(expr, i, depth, parts);
  }
  return parts;
}

// The bare assert `assert LEFT == RIGHT[, MESSAGE]` with a side that is only
// literals masked, as for an equality call; empty when `part` is no such
// equality (another comparison, a boolean operator, no comparison at all).
std::string MaskedBareAssert(std::string_view part) {
  constexpr std::string_view kAssert = "assert";
  std::string_view expr = part.substr(kAssert.size());
  BareAssertParts found = ScanBareAssert(expr);
  if (!found.plain || found.equality == std::string_view::npos) return "";
  std::string_view left = expr.substr(0, found.equality);
  std::string_view right =
      expr.substr(found.equality + 2, found.comma - found.equality - 2);
  return absl::StrCat(kAssert, IsLiteralArg(left) ? "\1" : left,
                      "==", IsLiteralArg(right) ? "\1" : right,
                      expr.substr(found.comma));
}

std::string FreeKey(const std::string &text, Lang lang) {
  if (size_t bare = text.find('\2'); bare != std::string::npos) {
    std::string masked =
        MaskedBareAssert(std::string_view(text).substr(bare + 1));
    return masked.empty() ? text
                          : absl::StrCat(text.substr(0, bare + 1), masked);
  }
  std::string canonical = CanonicalAssertion(text, lang);
  std::string masked = MaskedCall(canonical, lang);
  return masked.empty() ? canonical : masked;
}

// The lines `first` to `last` (counted from 1) of `contents`, joined.
std::string LinesOf(std::string_view contents, int first, int last) {
  std::vector<std::string_view> wanted;
  int at = 1;
  for (std::string_view line : absl::StrSplit(contents, '\n')) {
    if (at > last) break;
    if (at >= first) wanted.push_back(line);
    ++at;
  }
  return absl::StrJoin(wanted, "\n");
}

using StatementList = std::vector<const AssertionStatement *>;

// The statements of one function on each side of the commit that are not on
// the other, by text: a statement identical on both sides, wherever it
// moved within the function, is in neither.
struct FunctionChange {
  StatementList removed;
  StatementList added;
};

// The statements of `before` and of `after` without those they share, with
// multiplicity.
FunctionChange Difference(const StatementList &before,
                          const StatementList &after) {
  absl::flat_hash_map<std::string_view, int> in_after;
  for (const AssertionStatement *statement : after) ++in_after[statement->text];
  FunctionChange change;
  absl::flat_hash_map<std::string_view, int> shared;
  for (const AssertionStatement *statement : before) {
    if (int &count = in_after[statement->text]; count > 0) {
      --count;
      ++shared[statement->text];
    } else {
      change.removed.push_back(statement);
    }
  }
  for (const AssertionStatement *statement : after) {
    if (int &count = shared[statement->text]; count > 0) {
      --count;
    } else {
      change.added.push_back(statement);
    }
  }
  return change;
}

// Whether the statement `to` checks as much as `from`: the text around the two
// calls is the same and the call of `to` is as strict (IsAsStrict).
bool IsStatementAsStrict(std::string_view from, std::string_view to,
                         Lang lang) {
  std::optional<Call> before = ParseCall(from, lang);
  std::optional<Call> after = ParseCall(to, lang);
  if (!before || !after || before->close == std::string_view::npos ||
      after->close == std::string_view::npos ||
      from.substr(0, before->name) != to.substr(0, after->name) ||
      from.substr(before->close) != to.substr(after->close)) {
    return false;
  }
  auto read = [](std::string_view text, const Call &call) {
    std::vector<std::string> args;
    args.reserve(call.args.size());
    for (auto [begin, end] : call.args) {
      args.emplace_back(
          absl::StripAsciiWhitespace(text.substr(begin, end - begin)));
    }
    return AssertionCall{
        .name = std::string(text.substr(call.name, call.name_end - call.name)),
        .args = std::move(args)};
  };
  return IsAsStrict(read(from, *before), read(to, *after));
}

// What the change leaves unpaired: each removed statement pairs with the
// first added one that is free of it (FreeKey), once, and each left then with
// the first that checks as much (IsStatementAsStrict); `lost` are the removed
// ones that pair with none, `extra` the added ones that pair with none.
struct Unpaired {
  StatementList lost;
  StatementList extra;
};

Unpaired PairStatements(const FunctionChange &change, Lang lang) {
  absl::FixedArray<bool> used(change.added.size(), false);
  // The statements of `removed` that pair with no unused added one.
  auto pair_each =
      [&](const StatementList &removed,
          absl::FunctionRef<bool(const std::string &, const std::string &)>
              pairs) {
        StatementList left;
        for (const AssertionStatement *statement : removed) {
          size_t k = 0;
          while (k < used.size() &&
                 (used[k] || !pairs(statement->text, change.added[k]->text))) {
            ++k;
          }
          if (k == used.size()) {
            left.push_back(statement);
          } else {
            used[k] = true;
          }
        }
        return left;
      };
  Unpaired unpaired;
  unpaired.lost = pair_each(
      change.removed, [lang](const std::string &from, const std::string &to) {
        return FreeKey(from, lang) == FreeKey(to, lang);
      });
  unpaired.lost = pair_each(
      unpaired.lost, [lang](const std::string &from, const std::string &to) {
        return IsStatementAsStrict(from, to, lang);
      });
  for (size_t k = 0; k < used.size(); ++k) {
    if (!used[k]) unpaired.extra.push_back(change.added[k]);
  }
  return unpaired;
}

// What the statements say of a file: the findings, and the lines of the old
// file that statements cover (the line pairing leaves those to them).
struct StatementVerdict {
  std::vector<WeakensFinding> findings;
  absl::flat_hash_set<int> covered;
  bool read = false;  // the language has a reader: it judges its assertions
};

using StatementsByFunction = absl::btree_map<std::string, StatementList>;

StatementsByFunction ByFunction(const FileStatements &side) {
  StatementsByFunction by_function;
  for (const AssertionStatement &statement : side.statements) {
    by_function[statement.function].push_back(&statement);
  }
  return by_function;
}

// The finding for the lost `statement` of `function`: a changed value shown
// beside `partner` (an added statement of the function nothing pairs with, of
// `partner_file`), or a removed assertion when there is none.
WeakensFinding StatementFinding(const FileDiff &file,
                                const std::string &function,
                                const AssertionStatement &statement,
                                const AssertionStatement *partner,
                                const FileDiff &partner_file) {
  WeakensFinding finding{
      .kind = partner == nullptr ? WeakensFindingKind::kRemovedAssertion
                                 : WeakensFindingKind::kChangedValue,
      .file = file.path,
      .line = statement.first_line,
      .old_text = LinesOf(file.old_contents, statement.first_line,
                          statement.last_line)};
  if (partner == nullptr) {
    finding.name = function;
  } else {
    finding.new_text = LinesOf(partner_file.new_contents, partner->first_line,
                               partner->last_line);
  }
  return finding;
}

// Whether a line holds the name of an assertion macro or method as code: a
// name inside a literal (a table row that quotes an assertion, a line inside
// a raw string, which `closer` says it starts in) or a comment is none, so
// the line pairing keeps judging such a line.
bool NamesAssertion(std::string_view line, std::string_view closer, Lang lang) {
  for (size_t i = OpenLiteralEnd(line, closer); i < line.size();) {
    size_t end = TokenEnd(line, i, lang);
    if (IsNameStart(line[i]) && IsAssertionName(line.substr(i, end - i))) {
      return true;
    }
    i = end;
  }
  return false;
}

// Whether the diff removes every line of the old file (a deleted file, its
// new side being empty).
bool RemovesEveryLine(const FileDiff &file) {
  size_t removed = 0;
  for (const DiffHunk &hunk : file.hunks) {
    removed += static_cast<size_t>(absl::c_count_if(
        hunk.lines,
        [](const DiffHunkLine &line) { return line.marker == '-'; }));
  }
  size_t lines = static_cast<size_t>(absl::c_count(file.old_contents, '\n'));
  if (!file.old_contents.ends_with('\n')) ++lines;
  return removed == lines;
}

// Whether `function` is a test case of the old file that is gone from the new
// one and has its deleted-test finding (`deleted` names the identities).
bool IsDeletedCase(const std::string &function, const FileStatements &old_side,
                   const FileStatements &new_side,
                   const absl::flat_hash_set<std::string> &deleted) {
  auto test = old_side.tests.find(function);
  return !new_side.functions.contains(function) &&
         test != old_side.tests.end() && deleted.contains(test->second);
}

// What a statement is, for showing a lost one beside an extra one of its own
// kind: an assertion, a row of a loop's table, a loop's header (AddRows).
size_t KindOf(const AssertionStatement &statement) {
  if (statement.text.starts_with('\1')) return 1;
  return statement.text.starts_with('\3') ? 2 : 0;
}

// Appends `finding` to `findings`: a removed assertion that has the text of
// one of the function's already there is counted in it, not listed again.
void AddFinding(WeakensFinding finding, std::vector<WeakensFinding> &findings) {
  if (finding.kind == WeakensFindingKind::kRemovedAssertion) {
    for (WeakensFinding &known : findings) {
      if (known.kind == finding.kind && known.name == finding.name &&
          known.old_text == finding.old_text) {
        ++known.count;
        return;
      }
    }
  }
  findings.push_back(std::move(finding));
}

// The kinds of statement KindOf tells apart.
constexpr size_t kStatementKinds = 3;

// Adds the findings of the statements the pairing left: each lost one is
// shown beside an extra one of its own kind (an assertion, a row of a loop's
// table, a loop's header), once.
void AddUnpaired(const FileDiff &file, const std::string &function,
                 const Unpaired &unpaired, const FileDiff &partner_file,
                 std::vector<WeakensFinding> &findings) {
  std::array<StatementList, kStatementKinds> extras;
  for (const AssertionStatement *extra : unpaired.extra) {
    extras[KindOf(*extra)].push_back(extra);
  }
  std::array<size_t, kStatementKinds> used = {};
  for (const AssertionStatement *lost : unpaired.lost) {
    size_t kind = KindOf(*lost);
    const AssertionStatement *partner =
        used[kind] < extras[kind].size() ? extras[kind][used[kind]++] : nullptr;
    AddFinding(StatementFinding(file, function, *lost, partner, partner_file),
               findings);
  }
}

// The statements of a changed file on its two sides.
struct Reading {
  FileStatements old_side;
  FileStatements new_side;
};

std::vector<Reading> ReadSides(const std::vector<FileDiff> &files) {
  std::vector<Reading> readings;
  readings.reserve(files.size());
  for (const FileDiff &file : files) {
    readings.push_back(
        {.old_side = ReadStatements(file.path, file.old_contents),
         .new_side = ReadStatements(file.path, file.new_contents)});
  }
  return readings;
}

// The files that may be where a function moved to: those whose new side has
// a function that is gone from the old side of a file, and that had none of
// that name before. (Whether a test builds them is BuiltSources', which reads
// the BUILD files, so it asks about these only.)
absl::flat_hash_set<std::string> MoveTargets(
    const std::vector<FileDiff> &files, const std::vector<Reading> &readings) {
  absl::flat_hash_set<std::string> gone;
  for (const Reading &reading : readings) {
    for (const std::string &function : reading.old_side.functions) {
      if (!reading.new_side.functions.contains(function)) {
        gone.insert(function);
      }
    }
  }
  absl::flat_hash_set<std::string> targets;
  for (size_t k = 0; k < files.size(); ++k) {
    const FileStatements &before = readings[k].old_side;
    if (absl::c_any_of(readings[k].new_side.functions,
                       [&](const std::string &function) {
                         return gone.contains(function) &&
                                !before.functions.contains(function);
                       })) {
      targets.insert(files[k].path);
    }
  }
  return targets;
}

// Where a function that is gone from its file went: its statements in
// another file of the commit that a test builds, and the file.
struct Destination {
  const FileDiff *file = nullptr;
  const StatementList *statements = nullptr;
};
using Destinations = absl::flat_hash_map<std::string, Destination>;

// The functions that the files of `built` (the paths of the files a test
// builds) add: the new statements of each, to judge the lost statements of
// the function's old copy against. Until the graph check of row F1603 is
// wired into the gate, a file is built when its name is in the `srcs` of a
// test rule at the tip (BuiltSources); that check replaces this text one.
Destinations MovesOf(const std::vector<FileDiff> &files,
                     const std::vector<Reading> &readings,
                     const std::vector<StatementsByFunction> &new_by_function,
                     const absl::flat_hash_set<std::string> &built) {
  Destinations moves;
  for (size_t k = 0; k < files.size(); ++k) {
    if (!built.contains(files[k].path)) continue;
    for (const auto &[function, statements] : new_by_function[k]) {
      if (!readings[k].old_side.functions.contains(function)) {
        moves.try_emplace(function, Destination{.file = &files[k],
                                                .statements = &statements});
      }
    }
  }
  return moves;
}

// The statements the lost statements of `function` are judged against, and
// the file they are in: the function's own in the new file, or, when the
// function is gone from the file and moved to a built one, that copy's.
std::pair<const StatementList *, const FileDiff *> Counterpart(
    const std::string &function, const FileDiff &file,
    const FileStatements &new_side, StatementsByFunction &after,
    const Destinations &moves) {
  auto move = moves.find(function);
  if (move != moves.end() && !new_side.functions.contains(function)) {
    return {move->second.statements, move->second.file};
  }
  return {&after[function], &file};
}

// The findings of the statements of one file: every statement of a function
// that is on the old side and not on the new one pairs with one new
// statement of the same function that is not on the old, when FreeKey says
// they are free of each other, else it is a finding. A test case that is
// gone from the new file is the deleted-test finding's, whole, when that
// finding was made (`deleted` names the identities of those); any other
// function that is gone loses its statements one by one, against the copy
// the commit adds to another file when a test builds it (`moves`). Nothing
// is read of an added file, or of a language without a reader.
StatementVerdict StatementsOf(const FileDiff &file, const Reading &reading,
                              const absl::flat_hash_set<std::string> &deleted,
                              const Destinations &moves) {
  StatementVerdict verdict;
  if (file.old_contents.empty() ||
      (file.new_contents.empty() && !RemovesEveryLine(file))) {
    return verdict;
  }
  verdict.read = file.path.ends_with(".py") || LangOf(file.path) == Lang::kCpp;
  const FileStatements &old_side = reading.old_side;
  const FileStatements &new_side = reading.new_side;
  for (const AssertionStatement &statement : old_side.statements) {
    for (int line = statement.first_line; line <= statement.last_line; ++line) {
      verdict.covered.insert(line);
    }
  }
  StatementsByFunction before = ByFunction(old_side);
  StatementsByFunction after = ByFunction(new_side);
  for (const auto &[function, statements] : before) {
    if (IsDeletedCase(function, old_side, new_side, deleted)) continue;
    auto [target, partner_file] =
        Counterpart(function, file, new_side, after, moves);
    Unpaired unpaired =
        PairStatements(Difference(statements, *target), LangOf(file.path));
    AddUnpaired(file, function, unpaired, *partner_file, verdict.findings);
  }
  absl::c_stable_sort(verdict.findings,
                      [](const WeakensFinding &a, const WeakensFinding &b) {
                        return a.line < b.line;
                      });
  return verdict;
}

// The identities of the test cases the findings delete (the findings of the
// removed lines are no others).
absl::flat_hash_set<std::string> DeletedIdentities(
    const std::vector<WeakensFinding> &findings) {
  absl::flat_hash_set<std::string> deleted;
  for (const WeakensFinding &finding : findings) deleted.insert(finding.name);
  return deleted;
}

// Takes from the removed assertion lines of the hunks those the statements
// judge: the lines inside a statement of the old file, and, in a language
// they read, every line that names an assertion.
void LeaveToStatements(const StatementVerdict &statements, Lang lang,
                       std::vector<HunkSides> &hunks) {
  for (HunkSides &sides : hunks) {
    std::erase_if(sides.assertions, [&](const SideLine &line) {
      return (statements.read &&
              NamesAssertion(line.line->text, line.closer, lang)) ||
             statements.covered.contains(line.line->old_line);
    });
  }
}

// Where each string literal that starts a statement of a Python or Starlark
// file begins and ends.
std::vector<std::pair<size_t, size_t>> LeadingLiterals(
    std::string_view contents) {
  std::vector<std::pair<size_t, size_t>> literals;
  int depth = 0;
  bool starts = true;  // at the start of a logical line
  for (size_t i = 0; i < contents.size();) {
    char c = contents[i];
    size_t end = TokenEnd(contents, i, Lang::kHash);
    if (IsOpening(c)) ++depth;
    if (IsClosing(c)) --depth;
    bool quote = c == '"' || c == '\'';
    if (starts && quote) literals.emplace_back(i, end);
    if (c == '\n') {
      starts = depth == 0 && !absl::EndsWith(contents.substr(0, i), "\\");
    } else if (c != ' ' && c != '\t') {
      starts = false;
    }
    i = end;
  }
  return literals;
}

// The lines (counted from 1) of the docstrings of a Python or Starlark file: a
// statement that is one string literal has no effect, so it expects nothing.
absl::flat_hash_set<int> DocstringLines(std::string_view contents) {
  LineIndex index(contents);
  absl::flat_hash_set<int> lines;
  for (auto [begin, end] : LeadingLiterals(contents)) {
    size_t rest = contents.find_first_not_of(" \t", end);
    if (rest != std::string_view::npos && contents[rest] != '\n') continue;
    for (int line = index.LineOf(begin); line <= index.LineOf(end - 1);
         ++line) {
      lines.insert(line);
    }
  }
  return lines;
}

// Takes the lines of docstrings from what the line pairing reads of the hunks
// of a Python or Starlark file.
void LeaveOutDocstrings(const FileDiff &file, std::vector<HunkSides> &hunks) {
  if (!IsBuildFile(file.path) && !file.path.ends_with(".py") &&
      !file.path.ends_with(".bzl")) {
    return;
  }
  absl::flat_hash_set<int> before = DocstringLines(file.old_contents);
  for (HunkSides &sides : hunks) {
    std::erase_if(sides.assertions, [&](const SideLine &line) {
      return before.contains(line.line->old_line);
    });
  }
}

// The findings of one file's diff: the test cases it deletes (not re-added
// with the same identity in the commit) and the expected values it changes.
std::vector<WeakensFinding> FileFindings(
    const FileDiff &file, const Reading &reading, const Destinations &moves,
    const absl::flat_hash_set<std::string> &added,
    const absl::flat_hash_set<std::string> &macros) {
  std::vector<WeakensFinding> findings;
  std::vector<HunkSides> hunks = {};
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
  StatementVerdict statements =
      StatementsOf(file, reading, DeletedIdentities(findings), moves);
  LeaveToStatements(statements, LangOf(file.path), hunks);
  LeaveOutDocstrings(file, hunks);
  findings.insert(findings.end(), statements.findings.begin(),
                  statements.findings.end());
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
    const std::vector<FileDiff> &files, const std::vector<Reading> &readings,
    const absl::flat_hash_set<std::string> &built,
    const absl::flat_hash_set<std::string> &macros) {
  std::vector<WeakensFinding> findings;
  absl::flat_hash_set<std::string> added = AddedIdentities(files);
  std::vector<StatementsByFunction> new_by_function;
  new_by_function.reserve(readings.size());
  for (const Reading &reading : readings) {
    new_by_function.push_back(ByFunction(reading.new_side));
  }
  Destinations moves = MovesOf(files, readings, new_by_function, built);
  for (size_t k = 0; k < files.size(); ++k) {
    std::vector<WeakensFinding> file_findings =
        FileFindings(files[k], readings[k], moves, added, macros);
    findings.insert(findings.end(), file_findings.begin(), file_findings.end());
  }
  return findings;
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

// The texts of the .bzl files of the tree at the commit `id`.
absl::StatusOr<std::vector<std::string>> BzlTextsAt(CommandRunner &runner,
                                                    const std::string &id) {
  ASSIGN_OR_RETURN(std::string listing, Capture(runner, {"git", "ls-tree", "-r",
                                                         "--name-only", id}));
  std::vector<std::string> texts;
  for (std::string_view path : absl::StrSplit(listing, '\n')) {
    if (!path.ends_with(".bzl")) continue;
    ASSIGN_OR_RETURN(std::string text, FileAt(runner, id, path));
    texts.push_back(std::move(text));
  }
  return texts;
}

// Whether `path` is a BUILD or .bzl file.
bool IsStarlark(std::string_view path) {
  return IsBuildFile(path) || path.ends_with(".bzl");
}

// The constants among `names` that a BUILD or .bzl file makes tests from, at
// `revision`.
absl::StatusOr<absl::flat_hash_set<std::string>> MadeElsewhere(
    CommandRunner &runner, const std::string &revision,
    const absl::flat_hash_set<std::string> &names, const RosterRules &rules) {
  absl::flat_hash_set<std::string> made;
  if (names.empty()) return made;
  std::vector<std::string> argv = {"git", "grep", "-l", "-w", "-F"};
  for (const std::string &name :
       absl::btree_set<std::string>(names.begin(), names.end())) {
    argv.insert(argv.end(), {"-e", name});
  }
  argv.insert(argv.end(), {revision, "--", "*BUILD.bazel", "*.bzl"});
  ASSIGN_OR_RETURN(CommandResult found, runner.Run(argv));
  if (found.exit_code == 1) return made;  // git grep: no line matches
  if (found.exit_code != 0) {
    return InternalErrorBuilder()
           << "`" << absl::StrJoin(argv, " ") << "` exit " << found.exit_code
           << ": " << found.output;
  }
  for (std::string_view path :
       absl::StrSplit(found.output, '\n', absl::SkipEmpty())) {
    absl::ConsumePrefix(&path, absl::StrCat(revision, ":"));
    ASSIGN_OR_RETURN(std::string text, FileAt(runner, revision, path));
    for (const std::string &name : RostersOf(text, rules).loaded) {
      if (names.contains(name)) made.insert(name);
    }
  }
  return made;
}

// The rosters of the .bzl file `text`, those that only other files of
// `revision` make tests from among them.
absl::StatusOr<Rosters> BzlRosters(
    CommandRunner &runner, const std::string &revision, std::string_view text,
    const absl::flat_hash_set<std::string> &names, RosterRules rules) {
  ASSIGN_OR_RETURN(rules.constants,
                   MadeElsewhere(runner, revision, names, rules));
  return RostersOf(text, rules);
}

// Whether `files` lose a line: without one, no roster loses an entry.
bool RemovesALine(const std::vector<FileDiff> &files) {
  return absl::c_any_of(files, [](const FileDiff &file) {
    return absl::c_any_of(file.hunks, [](const DiffHunk &hunk) {
      return absl::c_any_of(hunk.lines, [](const DiffHunkLine &line) {
        return line.marker == '-';
      });
    });
  });
}

// The entries that the commit `id` takes from the lists that tests are made
// from. `files` are its BUILD and .bzl files, `texts` the .bzl files of the
// tree, `deleted` the files with test cases that it deletes.
absl::StatusOr<std::vector<WeakensFinding>> RosterFindings(
    CommandRunner &runner, const std::string &id,
    const std::vector<FileDiff> &files, const std::vector<std::string> &texts,
    const absl::flat_hash_set<std::string> &macros,
    const absl::flat_hash_set<std::string> &deleted) {
  if (!RemovesALine(files)) return std::vector<WeakensFinding>();
  RosterRules rules = {.macros = macros};
  for (const std::string &text : texts) {
    rules.parameters.merge(RostersOf(text, {.macros = macros}).parameters);
  }
  std::vector<RosterChange> changes;
  for (const FileDiff &file : files) {
    RosterChange &made = changes.emplace_back();
    made.path = file.path;
    made.before = RostersOf(file.old_contents, rules);
    made.after = RostersOf(file.new_contents, rules);
    if (IsBuildFile(file.path)) continue;
    // Asks who uses the file's constants only when one lost an entry.
    RosterRules all = rules;
    all.constants = made.before.constants;
    Rosters before = RostersOf(file.old_contents, all);
    Rosters after = RostersOf(file.new_contents, all);
    auto lost = [&](const Rosters &old_side, const Rosters &new_side) {
      return LostEntries(
                 {{.path = file.path, .before = old_side, .after = new_side}},
                 deleted)
          .size();
    };
    if (lost(before, after) == lost(made.before, made.after)) {
      continue;
    }
    ASSIGN_OR_RETURN(made.before,
                     BzlRosters(runner, absl::StrCat(id, "^"),
                                file.old_contents, before.constants, rules));
    ASSIGN_OR_RETURN(made.after, BzlRosters(runner, id, file.new_contents,
                                            after.constants, rules));
  }
  return LostEntries(changes, deleted);
}

// Whether the string token `token` of a BUILD file names `source`, a path
// relative to the file's package: bare, or as a label (`:source`,
// `//package:source`).
bool StringNames(std::string_view token, std::string_view source) {
  if (token.size() < 2 || (token.front() != '"' && token.front() != '\'')) {
    return false;
  }
  std::string_view value = token.substr(1, token.size() - 2);
  return value == source || value.ends_with(absl::StrCat(":", source));
}

// +1 for an opening bracket, -1 for a closing one, else 0.
int BracketDelta(char c) {
  return static_cast<int>(IsOpening(c)) - static_cast<int>(IsClosing(c));
}

// Whether the `srcs` attribute of the call `call` (its parentheses and what
// is between them) names `source`: a string of the attribute, up to the comma
// that ends it.
bool SrcsNames(std::string_view call, std::string_view source) {
  int depth = 0;
  bool in_srcs = false;
  for (size_t i = 0; i < call.size();) {
    size_t end = TokenEnd(call, i, Lang::kHash);
    std::string_view token = call.substr(i, end - i);
    if (end == i + 1) depth += BracketDelta(call[i]);
    if (depth == 1 && token == ",") {
      in_srcs = false;
    } else if (depth == 1 && token == "srcs") {
      in_srcs = true;
    } else if (in_srcs && StringNames(token, source)) {
      return true;
    }
    i = end;
  }
  return false;
}

// Whether the text of a BUILD file has a call of a macro whose name ends
// `_test` (a test rule, as StarlarkTest reads it) with `source` in its
// `srcs`. A text check; the graph check of F1603 replaces it.
bool NamesInTestSrcs(std::string_view build, std::string_view source) {
  int depth = 0;
  for (size_t i = 0; i < build.size();) {
    size_t end = TokenEnd(build, i, Lang::kHash);
    if (end == i + 1) depth += BracketDelta(build[i]);
    size_t open = SkipSpace(build, end);
    if (depth == 0 && IsNameStart(build[i]) && build.substr(open, 1) == "(" &&
        build.substr(i, end - i).ends_with("_test")) {
      end = BracketEnd(build, open, Lang::kHash);
      if (SrcsNames(build.substr(open, end - open), source)) return true;
    }
    i = end;
  }
  return false;
}

// Whether a test rule builds `path` at `tip`: the BUILD file of the file's
// package (the first BUILD.bazel from its directory up) names it in the
// `srcs` of a test rule (NamesInTestSrcs).
absl::StatusOr<bool> IsBuilt(CommandRunner &runner, const std::string &tip,
                             std::string_view path) {
  std::string_view directory = path;
  for (;;) {
    size_t slash = directory.rfind('/');
    bool top = slash == std::string_view::npos;
    directory = top ? std::string_view() : directory.substr(0, slash);
    std::string build_path =
        top ? "BUILD.bazel" : absl::StrCat(directory, "/BUILD.bazel");
    ASSIGN_OR_RETURN(std::string build, FileAt(runner, tip, build_path));
    if (!build.empty()) {
      return NamesInTestSrcs(build,
                             path.substr(top ? 0 : directory.size() + 1));
    }
    if (top) return false;
  }
}

// The paths among `paths` that a test rule builds at `tip` (IsBuilt).
absl::StatusOr<absl::flat_hash_set<std::string>> BuiltSources(
    CommandRunner &runner, const std::string &tip,
    const absl::flat_hash_set<std::string> &paths) {
  absl::flat_hash_set<std::string> built;
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(bool is_built, IsBuilt(runner, tip, path));
    if (is_built) built.insert(path);
  }
  return built;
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

// Sets the label of a deleted target of a BUILD file, //PACKAGE:NAME, unless
// the call has no name attribute: then its name is its macro's, and what the
// macro builds is not known.
void SetLabel(WeakensFinding &finding) {
  if (finding.kind != WeakensFindingKind::kDeletedTest) return;
  // A name with a format (`foo_%s_test`) is built by a comprehension: not a
  // label.
  if (absl::StartsWith(absl::StripLeadingAsciiWhitespace(finding.old_text),
                       absl::StrCat(finding.name, "(")) ||
      absl::StrContains(finding.name, '%')) {
    return;
  }
  std::string_view package = finding.file;
  size_t slash = package.find_last_of('/');
  package = slash == std::string_view::npos ? std::string_view()
                                            : package.substr(0, slash);
  finding.label = absl::StrCat("//", package, ":", finding.name);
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
      SetLabel(finding);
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

// The same for the entries of the lists that tests are made from, and for the
// cases.
absl::StatusOr<std::vector<WeakensFinding>> DropAdded(
    CommandRunner &runner, const std::string &base,
    std::vector<WeakensFinding> findings) {
  std::vector<WeakensFinding> kept;
  for (WeakensFinding &finding : findings) {
    if (finding.from_roster) {
      ASSIGN_OR_RETURN(std::string contents,
                       FileAt(runner, base, finding.file));
      if (!absl::StrContains(contents, finding.name)) continue;
    }
    kept.push_back(std::move(finding));
  }
  return DropAddedCases(runner, base, std::move(kept));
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

// The files that a commit changes, by what judges them.
struct ChangedFiles {
  std::vector<FileDiff> tests;
  std::vector<FileDiff> lists;
  std::vector<FileDiff> starlark;            // the BUILD and .bzl files
  absl::flat_hash_set<std::string> deleted;  // the test files it deletes
  std::vector<WeakensFinding> loosened;      // what the skip files say
};

// Reads the files that the commit `id` changes.
absl::StatusOr<ChangedFiles> ReadChanged(CommandRunner &runner,
                                         const std::string &id) {
  ASSIGN_OR_RETURN(
      std::string diff,
      Capture(runner, {"git", "diff-tree", "-p", "-U0", "--no-commit-id",
                       "--no-renames", "--root", id}));
  ASSIGN_OR_RETURN(std::vector<FileDiff> files, ParseWeakensDiff(diff));
  ChangedFiles changed;
  for (FileDiff &file : files) {
    bool is_test = IsTestFile(file.path);
    bool is_list = IsListFile(file.path);
    bool is_skips = IsSkipFile(file.path);
    // The BUILD and .bzl files are skip files too.
    if (!is_test && !is_list && !is_skips) continue;
    ASSIGN_OR_RETURN(file.old_contents,
                     FileAt(runner, absl::StrCat(id, "^"), file.path));
    ASSIGN_OR_RETURN(file.new_contents, FileAt(runner, id, file.path));
    if (is_skips) {
      std::vector<WeakensFinding> found = SkipFindings(file);
      changed.loosened.insert(changed.loosened.end(), found.begin(),
                              found.end());
    }
    if (is_list) changed.lists.push_back(file);
    // A file without cases, such as a shell script, is judged by nothing else.
    if (is_test && file.new_contents.empty() &&
        !DeclaredCases(file.path, file.old_contents).empty()) {
      changed.deleted.insert(file.path);
    }
    if (IsStarlark(file.path)) changed.starlark.push_back(file);
    if (is_test) changed.tests.push_back(std::move(file));
  }
  return changed;
}

// What the commit `id` does to the tests and the expectation files: the test
// sources' findings, then the files' (weakens_lists.h). The test-source checks
// look at the commit's test area only (IsTestFile): a
// reworded string in production code is no changed expectation. The expectation
// files are read whatever their directory. `tip` is the slice's last commit:
// the BUILD files that say which files a test builds are read there.
absl::StatusOr<std::vector<WeakensFinding>> CommitFindings(
    CommandRunner &runner, const std::string &id, const std::string &tip) {
  ASSIGN_OR_RETURN(ChangedFiles changed, ReadChanged(runner, id));
  // The targets the commit adds, wherever its BUILD files are: a need row of
  // one of them is no loosening.
  absl::flat_hash_set<std::string> added_targets;
  for (const FileDiff &file : changed.tests) {
    absl::flat_hash_set<std::string> added = AddedTargets(file);
    added_targets.insert(added.begin(), added.end());
  }
  for (const FileDiff &file : changed.lists) {
    std::vector<WeakensFinding> found = ListFindings(file, added_targets);
    changed.loosened.insert(changed.loosened.end(), found.begin(), found.end());
  }
  for (FileDiff &file : changed.tests) {
    RETURN_IF_ERROR(ElideSameTarget(runner, id, file));
  }
  std::vector<std::string> texts;
  if (!changed.starlark.empty()) {
    ASSIGN_OR_RETURN(texts, BzlTextsAt(runner, id));
  }
  absl::flat_hash_set<std::string> macros = JudgedMacros(texts);
  std::vector<Reading> readings = ReadSides(changed.tests);
  ASSIGN_OR_RETURN(
      absl::flat_hash_set<std::string> built,
      BuiltSources(runner, tip, MoveTargets(changed.tests, readings)));
  std::vector<WeakensFinding> findings =
      Findings(changed.tests, readings, built, macros);
  NameCases(changed.tests, findings);
  ASSIGN_OR_RETURN(std::vector<WeakensFinding> lost,
                   RosterFindings(runner, id, changed.starlark, texts, macros,
                                  changed.deleted));
  findings.insert(findings.end(), lost.begin(), lost.end());
  findings.insert(findings.end(), changed.loosened.begin(),
                  changed.loosened.end());
  return findings;
}

}  // namespace

std::optional<std::string> GtestCase(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  if (line.starts_with("//") || line.starts_with('*')) return std::nullopt;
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

// Whether `text` is `none` and nothing but punctuation, dashes and spaces
// after it, in any case: a claim that nothing is weakened, not a reason.
bool IsBareNone(std::string_view text) {
  std::string lower =
      absl::StrReplaceAll(absl::AsciiStrToLower(text),
                          {{"\xe2\x80\x94", "-"}, {"\xe2\x80\x93", "-"}});
  std::string_view rest = lower;
  if (!absl::ConsumePrefix(&rest, "none")) return false;
  return absl::c_all_of(rest, [](char c) {
    return absl::ascii_isspace(static_cast<unsigned char>(c)) ||
           absl::ascii_ispunct(static_cast<unsigned char>(c));
  });
}

// Whether `text` still ends in the `WHY` or `REASON` the line was copied
// with (ignoring the punctuation after it).
bool EndsInPlaceholder(std::string_view text) {
  while (!text.empty() &&
         absl::ascii_ispunct(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1);
  }
  std::string_view last = text.substr(text.find_last_of(" \t") + 1);
  if (text.find_last_of(" \t") == std::string_view::npos) last = text;
  return last == "WHY" || last == "REASON";
}

// What a `Weakens:` line is: no text, a bare `none`, a placeholder, or a
// reason.
enum class LineKind { kEmpty, kBareNone, kPlaceholder, kReason };

LineKind KindOf(const WeakensLine &line) {
  if (line.first.empty()) return LineKind::kEmpty;
  if (IsBareNone(line.text)) return LineKind::kBareNone;
  if (EndsInPlaceholder(line.text)) return LineKind::kPlaceholder;
  return LineKind::kReason;
}

// Whether `word` is in `text` as a whole word: not part of a longer one.
bool HasWord(std::string_view text, std::string_view word) {
  for (size_t at = text.find(word); at != std::string_view::npos;
       at = text.find(word, at + 1)) {
    size_t end = at + word.size();
    if ((at == 0 || !IsWordChar(text[at - 1])) &&
        (end == text.size() || !IsWordChar(text[end]))) {
      return true;
    }
  }
  return false;
}

// The files of the tree by base name: the paths that have it.
using TreeFiles = absl::flat_hash_map<std::string, std::vector<std::string>>;

std::string_view BaseName(std::string_view path) {
  return path.substr(path.find_last_of('/') + 1);
}

// Whether `base` is in `text` as a whole word with no `/` before it: a reason
// about tools/x names the file tools/x, not every file called x.
bool HasBaseName(std::string_view text, std::string_view base) {
  for (size_t at = text.find(base); at != std::string_view::npos;
       at = text.find(base, at + 1)) {
    size_t end = at + base.size();
    if ((at == 0 || (!IsWordChar(text[at - 1]) && text[at - 1] != '/')) &&
        (end == text.size() || !IsWordChar(text[end]))) {
      return true;
    }
  }
  return false;
}

// Whether `name` is more than an ordinary word: a qualified name (`Suite.Case`,
// `Class::Function`), or a name of more than one word (the target `foo_test`)
// that is not the macro the finding's own line calls.
bool IsUsableName(const WeakensFinding &finding, std::string_view name) {
  if (name.empty() || absl::StrContains(name, ' ')) return false;
  if (absl::StrContains(name, '.') || absl::StrContains(name, "::")) {
    return true;
  }
  if (!absl::StrContains(name, '_')) return false;
  return !absl::StartsWith(absl::StripLeadingAsciiWhitespace(finding.old_text),
                           absl::StrCat(name, "("));
}

// What `reason` names of `finding`: its file by path, or by base name when no
// other file of the tree has it, or its test by its whole name (`Suite.Case`
// or a target of more than one word that is no macro), as a whole word; empty
// when it names none.
std::string NamedBy(std::string_view reason, const WeakensFinding &finding,
                    const TreeFiles &tree) {
  if (HasWord(reason, finding.file)) return finding.file;
  if (!finding.label.empty() && NamesLabel(reason, finding.label)) {
    return finding.label;
  }
  std::string_view base = BaseName(finding.file);
  auto same = tree.find(base);
  bool shared = same != tree.end() &&
                absl::c_any_of(same->second, [&](const std::string &path) {
                  return path != finding.file;
                });
  if (!shared && HasBaseName(reason, base)) return std::string(base);
  for (const std::string &name : {finding.name, finding.test_case}) {
    if (IsUsableName(finding, name) && HasWord(reason, name)) return name;
  }
  return "";
}

// The reasons of the `Weakens:` lines of a message, each whole.
std::vector<std::string> ReasonsOf(std::string_view message) {
  std::vector<std::string> reasons;
  for (const WeakensLine &line : WeakensLinesOf(message)) {
    if (KindOf(line) == LineKind::kReason) reasons.push_back(line.text);
  }
  return reasons;
}

bool HasKind(std::string_view message, LineKind kind) {
  return absl::c_any_of(
      WeakensLinesOf(message),
      [kind](const WeakensLine &line) { return KindOf(line) == kind; });
}

}  // namespace

std::optional<std::string> WeakensWaiver(std::string_view message) {
  for (const WeakensLine &line : WeakensLinesOf(message)) {
    if (KindOf(line) == LineKind::kReason) return line.first;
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

bool WeakensCommit::Accepted() const {
  for (size_t at = 0; at < findings.size(); ++at) {
    if (!IsWaived(at)) return false;
  }
  return true;
}

bool WeakensReport::Accepted() const {
  return unusable.empty() &&
         absl::c_all_of(commits, [](const WeakensCommit &commit) {
           return commit.Accepted();
         });
}

namespace {

using Said = std::vector<std::pair<std::string, std::vector<std::string>>>;

// What of `said` (the reasons of each commit, by id) waives `finding` of the
// commit `own`: the first reason of another commit that names it.
std::optional<WeakensWaived> CoveredBy(const WeakensFinding &finding,
                                       const std::string &own, const Said &said,
                                       const TreeFiles &tree) {
  for (const auto &[id, reasons] : said) {
    if (id == own) continue;
    for (const std::string &reason : reasons) {
      std::string names = NamedBy(reason, finding, tree);
      if (names.empty()) continue;
      return WeakensWaived{
          .waived = true, .by = id, .reason = reason, .names = names};
    }
  }
  return std::nullopt;
}

// The files of the tree at `commit` by base name: one `git ls-tree`, asked
// only when a reason of another commit is being matched, to tell a base name
// that names a file from one that several files have.
absl::StatusOr<TreeFiles> FilesOf(CommandRunner &runner,
                                  const std::string &commit) {
  ASSIGN_OR_RETURN(
      std::string listing,
      Capture(runner, {"git", "ls-tree", "-r", "--name-only", commit}));
  TreeFiles tree;
  for (std::string_view path :
       absl::StrSplit(listing, '\n', absl::SkipEmpty())) {
    tree[std::string(BaseName(path))].emplace_back(path);
  }
  return tree;
}

// Whether the deleted target of `finding` is a native test rule written out
// whole: at the top of the file (a call inside a list comprehension is
// indented) with a literal name. What the gate lists as lost is then the
// label itself. A macro (`qemu_cc_test`) may add suffixes (_uml, _ext4,
// _test_uml) or build its names in a comprehension: what the gate will ask
// for cannot be known at commit time, and neither can whether the test ran at
// BASE (a `manual` tag keeps it out).
bool IsNativeRule(const WeakensFinding &finding) {
  return absl::c_any_of(
      std::initializer_list<std::string_view>{"cc_test(", "py_test(",
                                              "sh_test(", "java_test("},
      [&](std::string_view rule) {
        return absl::StartsWith(finding.old_text, rule);
      });
}

// Whether a reason of the range (`said`: the reasons of each commit) names
// `label`.
bool LabelNamed(const Said &said, std::string_view label) {
  return absl::c_any_of(said, [&](const auto &entry) {
    return absl::c_any_of(entry.second, [&](const std::string &reason) {
      return NamesLabel(reason, label);
    });
  });
}

// Judges the deleted targets of `report` that a reason waives: the gate asks
// for each test target that ran at BASE and not at TIP by its label in a
// `Weakens:` line of the range. A target still in its BUILD file at the last
// commit is no loss. When no reason of the range names the label, the gate
// will ask for it: a warning, and for a native rule the waiver does not hold.
absl::Status CheckLabels(CommandRunner &runner, const Said &said,
                         WeakensReport &report) {
  for (WeakensCommit &commit : report.commits) {
    for (size_t at = 0; at < commit.findings.size(); ++at) {
      const WeakensFinding &finding = commit.findings[at];
      if (finding.label.empty() || !commit.IsWaived(at) ||
          LabelNamed(said, finding.label)) {
        continue;
      }
      ASSIGN_OR_RETURN(std::string build,
                       FileAt(runner, report.last, finding.file));
      if (absl::StrContains(build,
                            absl::StrCat("name = \"", finding.name, "\""))) {
        continue;
      }
      commit.waived[at].missing_label = finding.label;
      if (IsNativeRule(finding)) commit.waived[at].waived = false;
    }
  }
  return absl::OkStatus();
}

// Covers the findings of `report` that no reason of their own commit waives
// with the reasons of `said` that name them.
void CoverFindings(const Said &said, const TreeFiles &tree,
                   WeakensReport &report) {
  for (WeakensCommit &commit : report.commits) {
    for (size_t at = 0; at < commit.findings.size(); ++at) {
      if (commit.waived[at].waived) continue;
      if (std::optional<WeakensWaived> by =
              CoveredBy(commit.findings[at], commit.id, said, tree)) {
        commit.waived[at] = *std::move(by);
      }
    }
  }
}

// Reads the reasons of every commit of `ids`; covers the findings of `report`
// that no reason of their own commit waives with the reasons of the other
// commits that name them, and judges the deleted targets.
absl::Status CoverByOtherCommits(CommandRunner &runner,
                                 const std::vector<std::string> &ids,
                                 WeakensReport &report) {
  Said said;
  bool any = false;
  for (const std::string &id : ids) {
    ASSIGN_OR_RETURN(std::string message,
                     Capture(runner, {"git", "log", "-1", "--format=%B", id}));
    said.emplace_back(id, ReasonsOf(message));
    any = any || !said.back().second.empty();
  }
  if (any && !report.Accepted()) {
    ASSIGN_OR_RETURN(TreeFiles tree, FilesOf(runner, report.last));
    CoverFindings(said, tree, report);
  }
  return CheckLabels(runner, said, report);
}

// Whether some finding of `report` is a deleted target with a label.
bool HasLabel(const WeakensReport &report) {
  return absl::c_any_of(report.commits, [](const WeakensCommit &commit) {
    return absl::c_any_of(commit.findings, [](const WeakensFinding &finding) {
      return !finding.label.empty();
    });
  });
}

// The waivers in the messages of the commits `ids` that waive nothing by their
// words alone. A waiver may be written on any commit of the slice, so those
// without a finding are read too.
absl::StatusOr<std::vector<WeakensUnusable>> UnusableOf(
    CommandRunner &runner, const std::vector<std::string> &ids) {
  std::vector<WeakensEntry> entries;
  std::vector<std::string> commits;  // the commit of each entry
  for (const std::string &id : ids) {
    ASSIGN_OR_RETURN(std::string message,
                     Capture(runner, {"git", "log", "-1", "--format=%B", id}));
    std::vector<WeakensLine> lines = WeakensLinesOf(message);
    if (lines.empty()) continue;
    ASSIGN_OR_RETURN(std::string date,
                     Capture(runner, {"git", "log", "-1", "--format=%as", id}));
    for (const WeakensLine &line : lines) {
      entries.push_back({.text = line.text, .date = date});
      commits.push_back(id);
    }
  }
  std::vector<WeakensUnusable> unusable;
  for (const UnusableWaiver &waiver : UnusableWaivers(entries)) {
    unusable.push_back({.commit = commits[waiver.entry],
                        .text = entries[waiver.entry].text,
                        .problem = waiver.problem});
  }
  return unusable;
}

}  // namespace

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
                     CommitFindings(runner, id, report.last));
    if (id != report.first) {
      ASSIGN_OR_RETURN(findings,
                       DropAdded(runner, absl::StrCat(report.first, "^"),
                                 std::move(findings)));
    }
    if (findings.empty()) continue;
    ASSIGN_OR_RETURN(std::string message,
                     Capture(runner, {"git", "log", "-1", "--format=%B", id}));
    WeakensCommit commit;
    commit.id = id;
    commit.findings = std::move(findings);
    commit.waiver = WeakensWaiver(message);
    commit.waived.resize(commit.findings.size());
    for (WeakensWaived &waived : commit.waived) {
      waived.waived = commit.waiver.has_value();
    }
    commit.bare_claim =
        !commit.waiver.has_value() && HasKind(message, LineKind::kBareNone);
    commit.placeholder =
        !commit.waiver.has_value() && HasKind(message, LineKind::kPlaceholder);
    commit.misplaced_waiver = !commit.waiver.has_value() &&
                              !commit.bare_claim && !commit.placeholder &&
                              HasLineStarting(message, "Weakens:");
    report.commits.push_back(std::move(commit));
  }
  // The gate judges the range as one (russ, 2026-12-12: "A full stack should
  // be tests-first, not each commit"): the reason may sit on any commit of
  // it, but it covers another commit's findings only where it names their
  // file or their test.
  if (!report.Accepted() || HasLabel(report)) {
    RETURN_IF_ERROR(CoverByOtherCommits(runner, ids, report));
  }
  ASSIGN_OR_RETURN(report.unusable, UnusableOf(runner, ids));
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
      return absl::StrCat(
          finding.from_roster ? "  lost from a list that tests are made from: "
                              : "  deleted test case: ",
          finding.name, " at ", finding.file, ":", finding.line,
          finding.label.empty() ? "" : absl::StrCat(" (", finding.label, ")"),
          "\n    - ", finding.old_text, "\n");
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
    case WeakensFindingKind::kRemovedAssertion:
      return absl::StrCat(
          "  removed assertion",
          finding.count > 1 ? absl::StrCat(" (", finding.count, " times)") : "",
          " at ", finding.file, ":", finding.line, " in ", finding.name,
          "\n    - ", Indented(finding.old_text), "\n");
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

// What waives finding `at` of `commit`, and what the gate will still ask for,
// as the lines under the finding.
std::string WaiverNote(const WeakensCommit &commit, size_t at) {
  std::string text;
  if (at < commit.waived.size() && !commit.waived[at].missing_label.empty()) {
    absl::StrAppend(
        &text, "    ", commit.IsWaived(at) ? "warning: " : "",
        "the gate will ask for ", commit.waived[at].missing_label,
        " named in a `Weakens:` line of the range if the test ran at BASE "
        "and does not at TIP: the reason does not name it",
        commit.IsWaived(at) ? " (a macro may build other names)" : "", "\n");
  }
  if (!commit.IsWaived(at)) return text;
  if (at >= commit.waived.size() || commit.waived[at].by.empty()) {
    absl::StrAppend(&text, "    waived by this commit's reason\n");
    return text;
  }
  const WeakensWaived &waived = commit.waived[at];
  absl::StrAppend(&text, "    waived by ", ShortId(waived.by),
                  "'s reason that names ", waived.names, ": ", waived.reason,
                  "\n");
  return text;
}

// The findings of a commit as the report prints them; of the loosened
// expectations of one file it prints the first few and counts the rest.
std::string FormatFindings(const WeakensCommit &commit) {
  std::string text;
  absl::btree_map<std::string, int> loosened;
  for (size_t at = 0; at < commit.findings.size(); ++at) {
    const WeakensFinding &finding = commit.findings[at];
    if (finding.kind == WeakensFindingKind::kLoosened &&
        ++loosened[finding.file] > kLoosenedShownPerFile) {
      continue;
    }
    absl::StrAppend(&text, FormatFinding(finding), WaiverNote(commit, at));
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
    "other trailers, or to another commit of the range with a reason that "
    "names the file or the test it is about. If nothing is weakened (the "
    "test got stricter, or the line is no expected value), the line is "
    "`Weakens: none: WHY`, with the reason in place of WHY: a bare `none`, or "
    "a line that still says WHY or REASON, is no reason. Either "
    "way send the line to its judge: the reviewer, or russ for a test under "
    "dcfs/. See docs/rules/process/test-weakening.md\n";

}  // namespace

namespace {

// The name of a finding's test to put in the line to add, empty for a
// finding of a list or of a case with none.
std::string_view TestOf(const WeakensFinding &finding) {
  if (!finding.label.empty()) return finding.label;
  if (finding.kind == WeakensFindingKind::kDeletedTest ||
      finding.kind == WeakensFindingKind::kRemovedAssertion) {
    return finding.name;
  }
  return finding.kind == WeakensFindingKind::kChangedValue
             ? std::string_view(finding.test_case)
             : std::string_view();
}

// The most tests the line to add names for one file.
constexpr size_t kMostTestsNamed = 1;

// The width of a line of a commit message (docs/style.md 7): a line the line
// to add would overrun is wrapped, the wrapped part indented, which the check
// that reads the trailer joins and the message check does not count.
constexpr size_t kMessageColumns = 72;

// The lines to add for the findings of `commit` that nothing waives: one per
// file, with the file and the tests already in them.
std::string LinesToAdd(const WeakensCommit &commit) {
  absl::btree_map<std::string, std::vector<std::string>> tests;
  for (size_t at = 0; at < commit.findings.size(); ++at) {
    if (commit.IsWaived(at)) continue;
    std::vector<std::string> &named = tests[commit.findings[at].file];
    std::string test(TestOf(commit.findings[at]));
    if (!test.empty() && !absl::c_linear_search(named, test)) {
      named.push_back(std::move(test));
    }
  }
  std::string text;
  for (const auto &[file, named] : tests) {
    std::string names;
    for (size_t at = 0; at < named.size() && at < kMostTestsNamed; ++at) {
      absl::StrAppend(&names, " ", named[at]);
    }
    std::string line = absl::StrCat("Weakens: ", file, names, ": WHY");
    if (line.size() > kMessageColumns && !names.empty()) {
      line = absl::StrCat("Weakens: ", file, "\n  ", names.substr(1), ": WHY");
    }
    absl::StrAppend(&text, "    ",
                    absl::StrReplaceAll(line, {{"\n", "\n    "}}), "\n");
  }
  return text;
}

// What is left refused, by commit, and the line to add with the file and the
// test of each uncovered finding already in it.
std::string FormatNotWaived(const WeakensReport &report) {
  std::string text;
  for (const WeakensCommit &commit : report.commits) {
    if (commit.Accepted()) continue;
    absl::StrAppend(&text, "not waived, commit ", ShortId(commit.id), ":\n");
    if (commit.bare_claim) {
      absl::StrAppend(
          &text,
          "  its `Weakens: none` line claims nothing is weakened, and the "
          "findings above say otherwise: `none` alone is no reason. "
          "`Weakens: none: WHY` is the form for a finding that is no "
          "weakening, `Weakens: REASON` for one that is\n");
    }
    if (commit.placeholder) {
      absl::StrAppend(&text,
                      "  its `Weakens:` line still says WHY or REASON: put "
                      "the reason in its place\n");
    }
    absl::StrAppend(
        &text,
        "  add to its message, or to another commit of the range, one line "
        "per file with the reason in place of WHY (the reason names the file "
        "or the test it is about):\n",
        LinesToAdd(commit));
  }
  return text;
}

}  // namespace

std::string FormatWeakensReport(const WeakensReport &report) {
  std::string text = absl::StrCat(
      "weakens: ", report.Accepted() ? "ACCEPTED" : "REJECTED",
      "\nslice: ", ShortId(report.first), "..", ShortId(report.last), "\n");
  for (const WeakensUnusable &waiver : report.unusable) {
    absl::StrAppend(&text, ShortId(waiver.commit), ": `Weakens: ", waiver.text,
                    "` waives no test: ", waiver.problem, "\n");
  }
  if (!report.unusable.empty()) {
    absl::StrAppend(&text, "fix: ", WaiverGrammar(), "\n");
  }
  if (report.commits.empty()) {
    absl::StrAppend(&text, "no findings\n");
    return text;
  }
  for (const WeakensCommit &commit : report.commits) {
    absl::StrAppend(&text, "commit ", ShortId(commit.id), ":\n");
    absl::StrAppend(&text, FormatFindings(commit));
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
  if (std::string not_waived = FormatNotWaived(report); !not_waived.empty()) {
    absl::StrAppend(&text, not_waived, kWeakensFix);
  }
  return text;
}

}  // namespace dcfs
