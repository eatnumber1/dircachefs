// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens_build.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "tools/weakens.h"
#include "tools/weakens_input_keys.h"
#include "tools/weakens_text.h"

namespace dcfs {
namespace {

// The rule: in a test rule, a removed element of `srcs` or `data` (a case or
// the data a test checks) not added back, an added tag, compatibility
// constraint, arg, env entry, copt or define, and a shard_count line (the
// test may leave the presubmit or check less) are findings; a change of the
// wiring (`deps`, `hdrs`, `visibility`, `linkopts`, or an element added to
// `srcs` or `data`) is not.
constexpr std::string_view kWiring[] = {"deps", "hdrs", "visibility",
                                        "linkopts"};

// A line cut to its code: string literals kept as `"..."` with their
// contents, comments gone.
struct Code {
  std::string text;                  // the code, each literal's body blanked
  std::vector<std::string> strings;  // the literals' bodies, in order
};

// A string literal of a line: its body, where it ends, and what closes it on a
// later line (empty: it ends on this one).
struct LineLiteral {
  std::string_view body;
  size_t end = 0;
  std::string closer;
};

// The literal that the quote at `line[i]` opens.
LineLiteral LiteralAt(std::string_view line, size_t i) {
  std::optional<LongLiteral> literal = LongLiteralAt(line, i);
  size_t body = literal ? literal->body : i + 1;
  size_t quotes = literal ? literal->closer.size() : 1;
  if (literal && !absl::StrContains(line.substr(body), literal->closer)) {
    return LineLiteral{.body = line.substr(body),
                       .end = line.size(),
                       .closer = std::move(literal->closer)};
  }
  size_t end = LiteralEnd(line, i);
  // A quote that nothing closes runs to the end of the line.
  bool closed = end >= body + quotes && line[end - 1] == line[i];
  return LineLiteral{
      .body = line.substr(body, end - body - (closed ? quotes : 0)),
      .end = end,
      .closer = ""};
}

// `closer` is what closes the literal that the line starts inside (empty:
// none), and after it the one the next line starts inside: a triple-quoted
// string may span lines.
Code Strip(std::string_view line, std::string &closer) {
  Code code;
  size_t i = 0;
  if (!closer.empty()) {
    size_t close = line.find(closer);
    if (close == std::string_view::npos) return code;
    i = close + closer.size();
    closer.clear();
  }
  while (i < line.size() && line[i] != '#') {
    if (line[i] != '"' && line[i] != '\'') {
      code.text += line[i++];
      continue;
    }
    LineLiteral literal = LiteralAt(line, i);
    code.text += "\"\"";
    code.strings.emplace_back(literal.body);
    closer = std::move(literal.closer);
    i = literal.end;
  }
  return code;
}

// The same, for a line that starts outside every literal.
Code Strip(std::string_view line) {
  std::string closer;
  return Strip(line, closer);
}

// The `name` of a line that starts `name = `, or none.
std::optional<std::string> AssignedName(std::string_view code) {
  code = absl::StripLeadingAsciiWhitespace(code);
  size_t end = 0;
  while (end < code.size() &&
         (absl::ascii_isalnum(static_cast<unsigned char>(code[end])) ||
          code[end] == '_')) {
    ++end;
  }
  std::string_view rest = absl::StripLeadingAsciiWhitespace(code.substr(end));
  if (end == 0 || !rest.starts_with("=") || rest.starts_with("==")) {
    return std::nullopt;
  }
  return std::string(code.substr(0, end));
}

// The macro called at the start of `code` (`name(`), or none.
std::optional<std::string> CalledMacro(std::string_view code) {
  code = absl::StripLeadingAsciiWhitespace(code);
  size_t end = 0;
  while (end < code.size() &&
         (absl::ascii_isalnum(static_cast<unsigned char>(code[end])) ||
          code[end] == '_')) {
    ++end;
  }
  if (end == 0 || end >= code.size() || code[end] != '(') return std::nullopt;
  return std::string(code.substr(0, end));
}

// Where a line is in a BUILD file: the macro of the call that holds it and
// the attribute it is an element of (empty on the call's own line).
struct Place {
  std::string macro;
  std::string attribute;
};

// The call `text` opens (`name(`), read after any `[` of a comprehension
// that opens on the same line (`[cc_test(`), or none.
std::optional<std::string> CalledMacroInComprehension(std::string_view text) {
  text.remove_prefix(std::min(text.find_first_not_of(" \t["), text.size()));
  return CalledMacro(text);
}

// The lines of a BUILD file, read down once: asked for each changed line of a
// large file, a walk up from every one took 142 s on one commit.
class BuildLines {
 public:
  explicit BuildLines(std::string_view contents) {
    std::optional<size_t> innermost;
    std::string closer;
    for (std::string_view line : absl::StrSplit(contents, '\n')) {
      open_at_.push_back(innermost);
      const std::string &text = codes_.emplace_back(Strip(line, closer)).text;
      for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c == '(' || c == '[' || c == '{') {
          openers_.push_back(
              {.text = text.substr(0, i + 1), .outer = innermost});
          innermost = openers_.size() - 1;
        } else if ((c == ')' || c == ']' || c == '}') && innermost) {
          innermost = openers_[*innermost].outer;
        }
      }
    }
  }

  // The code of each line, by index.
  const std::vector<Code> &codes() const { return codes_; }

  // The place of line `number` (1-based): its own `attribute =`, else the one
  // whose brackets hold it (the call's child), and the target's call: the
  // outermost open `(`, which a comprehension's `[` does not hide
  // (`[cc_test(`, or `[` alone then `host_sh_test(`), and a `glob(` or
  // `select(` in an attribute is inside, not it. With no `(` open, the call
  // is the line's own.
  Place PlaceOf(int number) const {
    Place place;
    // A number under 1 wraps round to one past the end.
    size_t at = static_cast<size_t>(number) - 1;
    if (at >= codes_.size()) return place;
    const Code &own = codes_[at];
    std::optional<std::string> attribute = AssignedName(own.text);
    std::vector<std::string_view> openers = OpenersAt(at);
    // The openers up to the outermost `(`: those inside the target's call.
    size_t inside = openers.size();
    std::string_view call = own.text;
    for (size_t i = openers.size(); i-- > 0;) {
      if (openers[i].ends_with("(")) {
        inside = i + 1;
        call = openers[i];
        break;
      }
    }
    std::optional<std::string> macro = CalledMacroInComprehension(call);
    if (!attribute && inside > 0) {
      attribute =
          AssignedName(inside >= 2 ? openers[inside - 2] : openers.front());
    }
    place.attribute = attribute.value_or("");
    place.macro = macro.value_or("");
    return place;
  }

 private:
  // A bracket that opens: its line's code up to it, and the one around it.
  struct Opener {
    std::string text;
    std::optional<size_t> outer;
  };

  // The text of each bracket open at the start of line `at` (0-based), up to
  // its opening bracket, innermost first.
  std::vector<std::string_view> OpenersAt(size_t at) const {
    std::vector<std::string_view> texts;
    for (std::optional<size_t> i = open_at_[at]; i; i = openers_[*i].outer) {
      texts.push_back(openers_[*i].text);
    }
    return texts;
  }

  std::vector<Code> codes_;
  std::vector<Opener> openers_;
  std::vector<std::optional<size_t>> open_at_;  // the innermost, by line
};

Place PlaceOf(std::string_view contents, int number) {
  return BuildLines(contents).PlaceOf(number);
}

// The brackets `code` opens less those it closes.
int BracketBalance(std::string_view code) {
  int balance = 0;
  for (char c : code) {
    if (c == '(' || c == '[' || c == '{') ++balance;
    if (c == ')' || c == ']' || c == '}') --balance;
  }
  return balance;
}

// Where the call that holds line `number` (1-based) of `codes` opens: the
// line (0-based) and column of the outermost `(` open at the start of the
// line, else the first `(` of the line itself (the end of the line when it
// has none, so that the call reads as empty). That is the target's call,
// also inside a comprehension (`[` alone on a line, or `[cc_test(`); a
// `glob(` or `select(` inside it is deeper. Brackets of other kinds
// (`[`, `{`) only count toward the balance.
std::pair<size_t, size_t> CallOpen(const std::vector<Code> &codes, int number) {
  std::optional<std::pair<size_t, size_t>> open;
  int balance = 0;
  size_t above = number > 1 ? static_cast<size_t>(number - 1) : 0;
  for (size_t at = above; at-- > 0;) {
    const Code &code = codes[at];
    for (size_t i = code.text.size(); i-- > 0;) {
      char c = code.text[i];
      if (c == ')' || c == ']' || c == '}') {
        ++balance;
      } else if (balance > 0 && (c == '(' || c == '[' || c == '{')) {
        --balance;
      } else if (c == '(') {
        open = std::make_pair(at, i);
      }
    }
  }
  if (open) return *open;
  const std::string &own = codes[static_cast<size_t>(number) - 1].text;
  return std::make_pair(static_cast<size_t>(number - 1),
                        std::min(own.find('('), own.size()));
}

// The code of line `at`, from the call's `(` on the line the call opens.
std::string_view CallText(const Code &code, size_t at,
                          std::pair<size_t, size_t> open) {
  std::string_view text = code.text;
  if (at == open.first) text.remove_prefix(open.second);
  return text;
}

// The expression of the `name = ...` line `code`: what follows the `=`,
// up to the first comma outside brackets (`name = "a", size = "s",` is
// `"a"`), whitespace outside literals dropped, literals in double quotes
// (`"x_"+fstype`, `"v_%s"%name`).
std::string NameExpression(const Code &code) {
  std::string_view text = code.text;
  text.remove_prefix(text.find('=') + 1);
  std::string expression;
  size_t next = 0;
  int depth = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    depth += BracketBalance(text.substr(i, 1));
    if (text[i] == ',' && depth <= 0) break;
    if (text.substr(i).starts_with("\"\"")) {
      absl::StrAppend(&expression, "\"", code.strings[next++], "\"");
      ++i;
    } else if (!absl::ascii_isspace(static_cast<unsigned char>(text[i]))) {
      expression += text[i];
    }
  }
  return expression;
}

// The first literal of a name `expression` (the target's name, or its
// pattern): what makes a target the same one when its name is respelled.
std::string FirstLiteral(const std::string &expression) {
  size_t begin = expression.find('"') + 1;
  return expression.substr(begin, expression.find('"', begin) - begin);
}

// The expression of the `name = ...` of the call that holds line `number`
// (1-based) of `build`: the first such line from the call's opening to
// the line that closes its bracket, or empty (a call with no name of its own,
// or a name with no literal). The whole expression is the name, so two
// comprehensions' `"x_" + f` and `"x_" + g` are two targets.
std::string CallName(const BuildLines &build, int number) {
  const std::vector<Code> &codes = build.codes();
  if (static_cast<size_t>(number - 1) >= codes.size()) return "";
  std::pair<size_t, size_t> open = CallOpen(codes, number);
  int depth = 0;
  for (size_t at = open.first; at < codes.size(); ++at) {
    const Code &code = codes[at];
    std::string_view text = CallText(code, at, open);
    if (depth == 1 && AssignedName(text) == "name" && !code.strings.empty()) {
      return NameExpression(code);
    }
    depth += BracketBalance(text);
    if (depth <= 0) break;
  }
  return "";
}

// Whether the added line `number` of `after` is in a call whose name no call
// of the old file, `before`, has: a new target, which weakens no test. Names
// are compared by their first literal, so a name respelled
// (`"a_%s_test" % f` for `% fs`) is the same target. Known limit: a renamed
// target is new too.
bool IsInNewTarget(const BuildLines &before, const BuildLines &after,
                   int number) {
  std::string name = CallName(after, number);
  if (name.empty()) return false;
  absl::flat_hash_set<std::string> names;
  for (const Code &code : before.codes()) {
    if (AssignedName(code.text) == "name" && !code.strings.empty()) {
      names.insert(FirstLiteral(NameExpression(code)));
    }
  }
  return !names.contains(FirstLiteral(name));
}

// Whether the macro of `place` is a test rule: named `_test`, or one of the
// `macros` that the .bzl files make one.
//
// Known limit: a tag or arg that reaches a call through a variable or
// constant (`tags = ["manual"] + X`, a list like _XFSTESTS_HEAVY_POSTSUBMIT)
// is not seen by a diff-line check; its edit is judged only if it lands on a
// quoted line inside a judged attribute.
bool IsTestRule(const Place &place,
                const absl::flat_hash_set<std::string> &macros) {
  return place.macro.ends_with("_test") || macros.contains(place.macro);
}

// Whether the line is an element of the `tests` of a `test_suite` call: a
// schedule, not a test rule. A macro that wraps `test_suite` is not seen: it
// builds the list from names, not quoted elements of a BUILD call.
bool IsSuiteTests(const Place &place) {
  return place.macro == "test_suite" && place.attribute == "tests";
}

bool Contains(const std::vector<std::string> &strings, std::string_view s) {
  return absl::c_linear_search(strings, s);
}

// What a removed literal and an added one must share to cancel: the name of
// the target (its `name` expression), the attribute and the literal. A call
// with no name literal has no key:
// it pairs with nothing, so its change is a finding ("when in doubt a
// finding").
std::optional<std::string> PairKey(const BuildLines &build, int number,
                                   const Place &place,
                                   std::string_view literal) {
  std::string name = CallName(build, number);
  if (name.empty()) return std::nullopt;
  return absl::StrCat(name, "\x01", place.attribute, "\x01", literal);
}

// Whether `keys` hold the pair key of `literal` at line `number` of `build`.
bool HasPair(const std::vector<std::string> &keys, const BuildLines &build,
             int number, const Place &place, std::string_view literal) {
  std::optional<std::string> key = PairKey(build, number, place, literal);
  return key && Contains(keys, *key);
}

// The pair keys of the literals of line `number` of `build`, whose text is
// `text`.
std::vector<std::string> LineKeys(const BuildLines &build, int number,
                                  std::string_view text) {
  std::vector<std::string> keys;
  Place place = build.PlaceOf(number);
  for (const std::string &s : Strip(text).strings) {
    std::optional<std::string> key = PairKey(build, number, place, s);
    if (key) keys.push_back(*std::move(key));
  }
  return keys;
}

// The pair keys of the literals of the lines of `file` with `marker`.
std::vector<std::string> LiteralsOf(const FileDiff &file, char marker) {
  std::vector<std::string> all;
  BuildLines build(marker == '+' ? file.new_contents : file.old_contents);
  for (const DiffHunk &hunk : file.hunks) {
    for (const DiffHunkLine &line : hunk.lines) {
      if (line.marker != marker) continue;
      int number = marker == '+' ? line.new_line : line.old_line;
      absl::c_move(LineKeys(build, number, line.text), std::back_inserter(all));
    }
  }
  return all;
}

// Whether `place` is an exclusion list of a suite macro: a name in it is a
// test that leaves a schedule. The list is explicit, from the `.bzl` defs of
// the tree, where only `daily_manual_tests_suite` has one (`not_daily`, a
// dict whose keys are the names); no other suite macro has a skip or
// exclude argument.
bool IsExclusionList(const Place &place) {
  return place.macro == "daily_manual_tests_suite" &&
         place.attribute == "not_daily";
}

// Whether `literal`, added to `attribute` of a test rule and not removed
// from the same attribute of the same target (`paired`), narrows what the test
// runs or checks, or takes it out of the presubmit.
bool IsJudgedAddition(const Place &place, bool paired) {
  std::string_view attribute = place.attribute;
  if (paired) return false;
  if (IsExclusionList(place)) return true;
  return attribute == "tags" || attribute == "target_compatible_with" ||
         attribute == "exec_compatible_with" || attribute == "args" ||
         attribute == "env" || attribute == "copts" || attribute == "defines";
}

// Whether `literal`, removed from `attribute` of a test rule and not added
// back to the same attribute of the same target (`paired`), drops a case or the
// data a test checks.
bool IsJudgedRemoval(std::string_view attribute, bool paired) {
  return !paired && (attribute == "srcs" || attribute == "data");
}

// Whether a line at `place` is judged: in a test rule, or a removal from a
// test suite's `tests` (an addition there is not).
bool IsJudgedPlace(const Place &place,
                   const absl::flat_hash_set<std::string> &macros,
                   bool is_added) {
  if (IsSuiteTests(place)) return !is_added;
  if (IsExclusionList(place)) return is_added;
  return IsTestRule(place, macros);
}

// Whether the removed `literal` of `place`, with `added` the literals added
// to the file, drops a case, data or a scheduled test; `paired` is whether
// it was added back to the same attribute of the same target.
bool IsJudgedRemovalAt(const Place &place, bool paired) {
  if (IsSuiteTests(place)) return !paired;
  return IsJudgedRemoval(place.attribute, paired);
}

// The literals of `text`, a line at `place`, that are judged: all, but of an
// exclusion list only the dict key (a name), not a reason or its
// continuation.
std::vector<std::string> LineLiterals(const Place &place,
                                      std::string_view text) {
  Code code = Strip(text);
  if (!IsExclusionList(place)) return code.strings;
  if (!absl::StartsWith(absl::StripLeadingAsciiWhitespace(code.text),
                        "\"\":")) {
    return {};
  }
  code.strings.resize(1);
  return code.strings;
}

// Whether the literal at `place`, `paired` or not, is a finding: a
// `shard_count` line always, else an addition or a removal by its rule.
bool IsJudgedLiteral(const Place &place, bool is_added, bool paired) {
  if (place.attribute == "shard_count") return true;
  return is_added ? IsJudgedAddition(place, paired)
                  : IsJudgedRemovalAt(place, paired);
}

// The findings of the changed line `line`; `other` holds the literals of the
// diff's other side (added back, or removed), and `before` and `after` are the
// sides of `file` that has the line.
void LineFindings(const FileDiff &file, const BuildLines &before,
                  const BuildLines &after, const DiffHunkLine &line,
                  const absl::flat_hash_set<std::string> &macros,
                  const std::vector<std::string> &other,
                  std::vector<WeakensFinding> &findings) {
  bool is_added = line.marker == '+';
  int number = is_added ? line.new_line : line.old_line;
  // An addition to a new target weakens no test.
  if (is_added && IsInNewTarget(before, after, number)) return;
  const BuildLines &build = is_added ? after : before;
  Place place = build.PlaceOf(number);
  if (!IsJudgedPlace(place, macros, is_added)) return;
  std::vector<std::string> literals = LineLiterals(place, line.text);
  if (place.attribute == "shard_count") literals = {""};
  for (const std::string &literal : literals) {
    if (!IsJudgedLiteral(place, is_added,
                         HasPair(other, build, number, place, literal))) {
      continue;
    }
    findings.push_back(WeakensFinding{
        .kind = WeakensFindingKind::kChangedValue,
        .file = file.path,
        .line = number,
        .old_text = is_added ? "" : line.text,
        .new_text = is_added ? line.text : "",
    });
    return;  // one finding per line
  }
}

}  // namespace

bool IsWiringLine(const FileDiff &file, const DiffHunkLine &line) {
  std::string_view contents =
      line.marker == '+' ? file.new_contents : file.old_contents;
  int number = line.marker == '+' ? line.new_line : line.old_line;
  Place place = PlaceOf(contents, number);
  return absl::c_linear_search(kWiring, place.attribute) ||
         place.attribute == "srcs" || place.attribute == "data";
}

absl::flat_hash_set<std::string> AddedTargets(const FileDiff &file) {
  absl::flat_hash_set<std::string> added;
  std::string_view path = file.path;
  size_t slash = path.rfind('/');
  std::string_view base =
      path.substr(slash == std::string_view::npos ? 0 : slash + 1);
  if (base != "BUILD.bazel") return added;
  std::string_view package = slash == std::string_view::npos
                                 ? std::string_view()
                                 : path.substr(0, slash);
  absl::flat_hash_set<std::string> before;
  for (std::string_view line : absl::StrSplit(file.old_contents, '\n')) {
    Code code = Strip(line);
    if (AssignedName(code.text) == "name" && !code.strings.empty()) {
      before.insert(code.strings.front());
    }
  }
  for (std::string_view line : absl::StrSplit(file.new_contents, '\n')) {
    Code code = Strip(line);
    if (AssignedName(code.text) != "name" || code.strings.empty()) continue;
    const std::string &name = code.strings.front();
    // A name built with `%` is a pattern, not a label.
    if (before.contains(name) || absl::StrContains(name, '%')) continue;
    added.insert(absl::StrCat("//", package, ":", name));
  }
  return added;
}

std::vector<WeakensFinding> BuildFindings(
    const FileDiff &file, const absl::flat_hash_set<std::string> &macros) {
  std::vector<std::string> removed = LiteralsOf(file, '-');
  std::vector<std::string> added = LiteralsOf(file, '+');
  BuildLines before(file.old_contents);
  BuildLines after(file.new_contents);
  std::vector<WeakensFinding> findings;
  for (const DiffHunk &hunk : file.hunks) {
    for (const DiffHunkLine &line : hunk.lines) {
      if (line.marker != '-' && line.marker != '+') continue;
      bool is_added = line.marker == '+';
      LineFindings(file, before, after, line, macros,
                   is_added ? removed : added, findings);
    }
  }
  return findings;
}

namespace {

// ---- Rewiring to the same target ---------------------------------------

// A changed line is no finding when it names the same target or the same
// value as its old line: a label L_old that the new line spells as L_new,
// an `alias()` whose `actual` is L_old (one level or a chain, each alias read
// from its package's BUILD.bazel at the commit), or an `env` key renamed
// with its value unchanged while the test's own sources, in the same commit,
// stop naming the old key and name the new one, or an `env` entry added whose
// whole value is one make-variable expansion of a label (`$(rootpath L)` and
// its siblings) while the test's own sources, in the same commit, name its key
// as a new word. This rule is not a proof: a new source line can read the
// added path input to relax a test (`if (getenv("NEW_PATH")) GTEST_SKIP()`,
// or a skip when the file at the path exists) and the rule passes it. That is
// accepted because such a skip is new source code in the same diff, which the
// one review reads; weakens is the backstop for changed expectations, not for
// new logic. What cannot be read (a
// select, a variable, an alias a macro computes) is not an alias.

constexpr std::string_view kNameChars = "_./+-";
constexpr std::string_view kRepoChars = "_.~+-";
// Before a label's first character, these mean it is in a longer word.
constexpr std::string_view kInsideChars = "_./+-@:";
// Before the colon of a relative label.
constexpr std::string_view kBeforeRelative = "\"' (";
constexpr int kMaxAliasChain = 8;
constexpr char kLabelMark = '\x01';

bool IsNameChar(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) ||
         absl::StrContains(kNameChars, c);
}

bool IsRepoChar(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) ||
         absl::StrContains(kRepoChars, c);
}

size_t SkipWhile(std::string_view text, size_t at, bool (*ok)(char)) {
  while (at < text.size() && ok(text[at])) ++at;
  return at;
}

// The canonical form of the label of `repo`, `package` and `name`.
std::string Canonical(std::string_view repo, std::string_view package,
                      std::string_view name) {
  if (repo.empty()) return absl::StrCat("//", package, ":", name);
  return absl::StrCat("@", repo, "//", package, ":", name);
}

// A label read from a line: where it ends and its canonical form.
struct LabelSpan {
  size_t end = 0;
  std::string label;
};

// The package-and-name part of a label that starts with `//` at `line[at]`;
// without a `:name` the name is the package's last component.
std::optional<LabelSpan> ScanPackageLabel(std::string_view repo,
                                          std::string_view line, size_t at) {
  size_t package_begin = at + 2;
  size_t package_end = SkipWhile(line, package_begin, IsNameChar);
  std::string_view package =
      line.substr(package_begin, package_end - package_begin);
  if (line.substr(package_end).starts_with(":")) {
    size_t name_end = SkipWhile(line, package_end + 1, IsNameChar);
    std::string_view name =
        line.substr(package_end + 1, name_end - package_end - 1);
    return LabelSpan{.end = name_end, .label = Canonical(repo, package, name)};
  }
  // No slash: rfind is npos, and npos + 1 wraps to 0, the whole package.
  std::string_view name = package.substr(package.rfind('/') + 1);
  if (name.empty()) return std::nullopt;
  return LabelSpan{.end = package_end, .label = Canonical(repo, package, name)};
}

// `@repo//package:name`, `@@repo//...` or the bare `@repo`.
std::optional<LabelSpan> ScanExternal(std::string_view line, size_t at) {
  std::string_view rest = line.substr(at + 1);
  absl::ConsumePrefix(&rest, "@");
  size_t begin = line.size() - rest.size();
  size_t end = SkipWhile(line, begin, IsRepoChar);
  if (end == begin) return std::nullopt;
  std::string_view repo = line.substr(begin, end - begin);
  if (line.substr(end).starts_with("//")) {
    return ScanPackageLabel(repo, line, end);
  }
  return LabelSpan{.end = end, .label = Canonical(repo, "", repo)};
}

// `:name`, relative to `package`, after a quote, a space or a paren.
std::optional<LabelSpan> ScanRelative(std::string_view package,
                                      std::string_view line, size_t at) {
  if (!absl::StrContains(kBeforeRelative, line[at - 1])) return std::nullopt;
  size_t end = SkipWhile(line, at + 1, IsNameChar);
  if (end == at + 1) return std::nullopt;
  return LabelSpan{
      .end = end,
      .label = Canonical("", package, line.substr(at + 1, end - at - 1))};
}

// The label that starts at `line[at]` (`at` is at least one: the line has a
// space put before it), or none. Relative labels are read only in a BUILD
// file (`relative_ok`): in a .bzl file they are the caller's.
std::optional<LabelSpan> ScanLabel(std::string_view package, bool relative_ok,
                                   std::string_view line, size_t at) {
  char before = line[at - 1];
  bool inside = absl::ascii_isalnum(static_cast<unsigned char>(before)) ||
                absl::StrContains(kInsideChars, before);
  if (line[at] == '@') {
    return inside ? std::nullopt : ScanExternal(line, at);
  }
  if (line.substr(at).starts_with("//")) {
    return inside ? std::nullopt : ScanPackageLabel("", line, at);
  }
  if (line[at] == ':' && relative_ok) return ScanRelative(package, line, at);
  return std::nullopt;
}

// A line with each label replaced by a mark, and the labels in order.
struct Shape {
  std::string text;
  std::vector<std::string> labels;
};

Shape ShapeOf(std::string_view package, bool relative_ok,
              std::string_view line) {
  // A space before the line, so that every label has a character before it.
  std::string padded =
      absl::StrCat(" ", absl::StripLeadingAsciiWhitespace(line));
  Shape shape;
  for (size_t i = 1; i < padded.size();) {
    std::optional<LabelSpan> span = ScanLabel(package, relative_ok, padded, i);
    if (!span.has_value()) {
      shape.text += padded[i++];
      continue;
    }
    shape.text += kLabelMark;
    shape.labels.push_back(std::move(span->label));
    i = span->end;
  }
  return shape;
}

using AliasMap = absl::flat_hash_map<std::string, std::string>;

// Whether `after`, the code after an argument's word, is `= "..." ,` or
// `= "..." )`: a plain string argument (not a select, a variable or a sum).
bool IsPlainStringArgument(std::string_view after) {
  after = absl::StripLeadingAsciiWhitespace(after);
  if (!absl::ConsumePrefix(&after, "=")) return false;
  after = absl::StripLeadingAsciiWhitespace(after);
  if (!absl::ConsumePrefix(&after, "\"\"")) return false;
  after = absl::StripLeadingAsciiWhitespace(after);
  return after.starts_with(",") || after.starts_with(")");
}

// The identifier at `text[at]`, or empty.
std::string_view ArgumentWord(std::string_view text, size_t at) {
  if (!absl::ascii_isalpha(static_cast<unsigned char>(text[at])) &&
      text[at] != '_') {
    return "";
  }
  return text.substr(at, SkipWhile(text, at, IsNameChar) - at);
}

// The index of the literal that is the `name` and of the one that is the
// `actual` of an `alias(` call.
struct AliasArguments {
  std::optional<size_t> name_at;
  std::optional<size_t> actual_at;
};

// Reads `text`, the code of an `alias(` call with each literal blanked to
// `""`: the `name` and `actual` that are plain string arguments.
AliasArguments ReadAliasArguments(std::string_view text) {
  AliasArguments arguments;
  size_t literal = 0;
  int depth = 0;
  for (size_t p = 0; p < text.size();) {
    if (text[p] == '"') {
      ++literal;
      p += 2;
      continue;
    }
    std::string_view word = depth == 1 ? ArgumentWord(text, p) : "";
    depth += BracketBalance(text.substr(p, 1));
    p += word.empty() ? 1 : word.size();
    if (word.empty() || !IsPlainStringArgument(text.substr(p))) continue;
    if (word == "name") arguments.name_at = literal;
    if (word == "actual") arguments.actual_at = literal;
  }
  return arguments;
}

// The code of the call that starts at `lines[at]`, each literal blanked to
// `""` and the literals in `strings`; `at` ends on the call's last line.
std::string CallCode(const std::vector<std::string_view> &lines, size_t &at,
                     std::vector<std::string> &strings) {
  std::string joined;
  int depth = 0;
  for (; at < lines.size(); ++at) {
    Code code = Strip(lines[at]);
    absl::StrAppend(&joined, code.text, " ");
    for (std::string &s : code.strings) strings.push_back(std::move(s));
    depth += BracketBalance(code.text);
    if (depth <= 0) return joined;
  }
  joined.clear();  // a call that never closes is not read
  return joined;
}

// The `name` to `actual` pairs of the top-level `alias(...)` calls of
// `text`, the BUILD.bazel of `package`.
AliasMap ReadAliasCalls(std::string_view package, std::string_view text) {
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  AliasMap aliases;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (!lines[i].starts_with("alias(")) continue;
    std::vector<std::string> strings;
    std::string joined = CallCode(lines, i, strings);
    AliasArguments arguments = ReadAliasArguments(joined);
    if (!arguments.name_at || !arguments.actual_at) continue;
    Shape actual = ShapeOf(package, true, strings[*arguments.actual_at]);
    if (actual.text == std::string(1, kLabelMark)) {
      aliases[strings[*arguments.name_at]] = actual.labels[0];
    }
  }
  return aliases;
}

// The files the matching reads (the commit's text of each, by path).
using Texts = FileTexts;
using Wanted = absl::flat_hash_set<std::string>;

// What a label stands for: the labels an alias chain leads to, read from the
// BUILD.bazel of each package in `texts`; a file not read yet is added to
// `wanted` and its aliases are unknown.
class Resolver {
 public:
  Resolver(const Texts &texts, Wanted &wanted)
      : texts_(texts), wanted_(wanted) {}

  // Whether `now` is `before` or an alias chain from `now` reaches it.
  bool Stands(const std::string &now, const std::string &before) {
    std::string at = now;
    for (int hop = 0; hop < kMaxAliasChain; ++hop) {
      if (at == before) return true;
      std::optional<std::string> next = ActualOf(at);
      if (!next.has_value()) return false;
      at = std::move(*next);
    }
    return false;
  }

 private:
  std::optional<std::string> ActualOf(const std::string &label) {
    if (!label.starts_with("//")) return std::nullopt;
    size_t colon = label.find(':');
    std::string package = label.substr(2, colon - 2);
    const AliasMap *aliases = AliasesOf(package);
    if (aliases == nullptr) return std::nullopt;
    auto at = aliases->find(label.substr(colon + 1));
    if (at == aliases->end()) return std::nullopt;
    return at->second;
  }

  const AliasMap *AliasesOf(const std::string &package) {
    if (auto cached = cache_.find(package); cached != cache_.end()) {
      return &cached->second;
    }
    std::string path =
        package.empty() ? "BUILD.bazel" : absl::StrCat(package, "/BUILD.bazel");
    auto text = texts_.find(path);
    if (text == texts_.end()) {
      wanted_.insert(path);
      return nullptr;
    }
    return &cache_.emplace(package, ReadAliasCalls(package, text->second))
                .first->second;
  }

  const Texts &texts_;
  Wanted &wanted_;
  absl::flat_hash_map<std::string, AliasMap> cache_;
};

// The `"key":` that starts an env entry of `text`: what is before it (a
// `env = {` or nothing), the key and what follows it.
struct KeyedLine {
  std::string_view prefix;
  std::string_view key;
  std::string_view rest;
};

std::optional<KeyedLine> SplitKey(std::string_view text) {
  text = absl::StripLeadingAsciiWhitespace(text);
  size_t open = text.find_first_of("\"'");
  if (open == std::string_view::npos) return std::nullopt;
  std::string_view prefix = absl::StripAsciiWhitespace(text.substr(0, open));
  if (!prefix.empty() && !prefix.ends_with("{")) return std::nullopt;
  size_t close = text.find(text[open], open + 1);
  if (close == std::string_view::npos) return std::nullopt;
  std::string_view key = text.substr(open + 1, close - open - 1);
  std::string_view rest = text.substr(close + 1);
  if (key.empty() || SkipWhile(key, 0, IsNameChar) != key.size() ||
      !absl::StripLeadingAsciiWhitespace(rest).starts_with(":")) {
    return std::nullopt;
  }
  return KeyedLine{.prefix = prefix, .key = key, .rest = rest};
}

// Whether `value` is exactly one expansion `$(rootpath L)` (or rootpaths,
// location, locations, execpath, execpaths) of a label, nothing else.
bool IsPathExpansion(std::string_view value) {
  if (!absl::ConsumePrefix(&value, "$(") || !absl::ConsumeSuffix(&value, ")")) {
    return false;
  }
  size_t space = value.find(' ');
  if (space == std::string_view::npos) return false;
  std::string_view function = value.substr(0, space);
  std::string_view label = value.substr(space + 1);
  constexpr std::string_view kFunctions[] = {"rootpath", "rootpaths",
                                             "location", "locations",
                                             "execpath", "execpaths"};
  return absl::c_linear_search(kFunctions, function) && !label.empty() &&
         label.find_first_of(" \t)($\"'") == std::string_view::npos;
}

// The value of the env entry `rest` (what follows its key), when it is one
// quoted string and no more than closers and commas after it.
std::optional<std::string_view> EntryValue(std::string_view rest) {
  // SplitKey saw to the colon that starts `rest`.
  rest = absl::StripLeadingAsciiWhitespace(rest).substr(1);
  rest = absl::StripLeadingAsciiWhitespace(rest);
  if (!rest.starts_with('"') && !rest.starts_with('\'')) return std::nullopt;
  size_t close = rest.find(rest[0], 1);
  if (close == std::string_view::npos) return std::nullopt;
  if (rest.substr(close + 1).find_first_not_of(" \t,})") !=
      std::string_view::npos) {
    return std::nullopt;
  }
  return rest.substr(1, close - 1);
}

bool IsWordChar(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// Whether `text` names `word` as an identifier (not inside a longer one).
bool NamesWord(std::string_view text, std::string_view word) {
  for (size_t at = text.find(word); at != std::string_view::npos;
       at = text.find(word, at + 1)) {
    size_t after = at + word.size();
    if ((at == 0 || !IsWordChar(text[at - 1])) &&
        (after >= text.size() || !IsWordChar(text[after]))) {
      return true;
    }
  }
  return false;
}

// Whether `code`, a line of `name = [...]`, is plain data: strings, commas
// and brackets, and the name and `=` that start the list.
bool IsPlainList(const Code &code, std::string_view name) {
  std::string rest = absl::StrReplaceAll(
      code.text,
      {{"\"\"", ""}, {",", ""}, {"[", ""}, {"]", ""}, {" ", ""}, {"\t", ""}});
  return rest.empty() || rest == absl::StrCat(name, "=");
}

// The files named by the `srcs` of the call that holds line `number` of
// `contents`, as plain strings; none when the list is not plain strings. A
// call that never closes is read to the end of the file.
std::vector<std::string> CallSources(std::string_view contents, int number) {
  BuildLines build(contents);
  const std::vector<Code> &codes = build.codes();
  std::vector<std::string> sources;
  int depth = 0;
  bool in_srcs = false;
  std::pair<size_t, size_t> open = CallOpen(codes, number);
  for (size_t at = open.first; at < codes.size(); ++at) {
    const Code &code = codes[at];
    std::string_view text = CallText(code, at, open);
    bool in_list = in_srcs || (depth == 1 && AssignedName(text) == "srcs");
    if (in_list && !IsPlainList(code, "srcs")) {
      sources.clear();
      return sources;
    }
    if (in_list) {
      sources.insert(sources.end(), code.strings.begin(), code.strings.end());
    }
    depth += BracketBalance(text);
    in_srcs = in_list && depth > 1;
    if (depth <= 0) break;
  }
  return sources;
}

// The directory of `path`, empty for a file at the root.
std::string PackageOfPath(std::string_view path) {
  size_t slash = path.rfind('/');
  return std::string(slash == std::string_view::npos ? ""
                                                     : path.substr(0, slash));
}

// The matching of one file's hunks.
class Matcher {
 public:
  Matcher(const FileDiff &file, const Texts &texts, Wanted &wanted)
      : file_(file),
        texts_(texts),
        wanted_(wanted),
        resolver_(texts, wanted),
        package_(PackageOfPath(file.path)),
        relative_ok_(file.path.ends_with("BUILD.bazel")) {}

  Shape ShapeOfLine(const DiffHunkLine &line) const {
    return ShapeOf(package_, relative_ok_, line.text);
  }

  // Whether the added line `now` says what the removed line `before` said.
  bool Equivalent(const DiffHunkLine &before, const Shape &before_shape,
                  const DiffHunkLine &now, const Shape &now_shape) {
    if (absl::StripLeadingAsciiWhitespace(before.text) ==
        absl::StripLeadingAsciiWhitespace(now.text)) {
      return false;
    }
    return Agree(before_shape, now_shape) || KeyRenamed(before, now);
  }

  // Whether the added line `now` is an env entry whose value is one path
  // expansion and whose key the test's sources newly read in this commit.
  bool PathAdded(const DiffHunkLine &now) {
    std::optional<KeyedLine> entry = SplitKey(now.text);
    if (!entry) return false;
    std::optional<std::string_view> value = EntryValue(entry->rest);
    if (!value || !IsPathExpansion(*value)) return false;
    return NewlyRead(now, entry->key);
  }

  // Whether the plain-string sources of the call of `now`, an env line, name
  // `key` as a word at the commit and none of them did at its parent.
  bool NewlyRead(const DiffHunkLine &now, std::string_view key) {
    if (PlaceOf(file_.new_contents, now.new_line).attribute != "env") {
      return false;
    }
    bool names_new = false;
    for (const std::string &source :
         CallSources(file_.new_contents, now.new_line)) {
      if (source.starts_with(":") || source.starts_with("//") ||
          source.starts_with("@")) {
        continue;
      }
      Read state = ReadState(source, key);
      if (state == Read::kUnknown || state == Read::kBefore) return false;
      names_new |= state == Read::kNow;
    }
    return names_new;
  }

 private:
  // What a source says of `key`: not read yet, named at the parent, named
  // only at the commit, or at neither.
  enum class Read { kUnknown, kBefore, kNow, kNever };

  Read ReadState(const std::string &source, std::string_view key) {
    std::string path =
        package_.empty() ? source : absl::StrCat(package_, "/", source);
    std::string before_path = absl::StrCat(kAtParent, path);
    auto text = texts_.find(path);
    auto parent = texts_.find(before_path);
    bool unknown = false;
    if (text == texts_.end()) {
      wanted_.insert(path);
      unknown = true;
    }
    if (parent == texts_.end()) {
      wanted_.insert(before_path);
      unknown = true;
    }
    if (unknown) return Read::kUnknown;
    if (NamesWord(parent->second, key)) return Read::kBefore;
    return NamesWord(text->second, key) ? Read::kNow : Read::kNever;
  }

  // Whether `now` is `before` with each label as itself or as an alias that
  // stands for it.
  bool Agree(const Shape &before, const Shape &now) {
    if (before.text != now.text) return false;
    for (size_t i = 0; i < before.labels.size(); ++i) {
      if (!resolver_.Stands(now.labels[i], before.labels[i])) return false;
    }
    return true;
  }

  // Whether the two lines are an env entry with the same value under another
  // key that the test's sources, in this commit, spell the new way.
  bool KeyRenamed(const DiffHunkLine &before, const DiffHunkLine &now) {
    std::optional<KeyedLine> old_key = SplitKey(before.text);
    std::optional<KeyedLine> new_key = SplitKey(now.text);
    if (!old_key || !new_key || old_key->key == new_key->key ||
        old_key->prefix != new_key->prefix) {
      return false;
    }
    if (!Agree(ShapeOf(package_, relative_ok_, old_key->rest),
               ShapeOf(package_, relative_ok_, new_key->rest))) {
      return false;
    }
    return SourcesRenamed(now, old_key->key, new_key->key);
  }

  bool SourcesRenamed(const DiffHunkLine &now, std::string_view old_key,
                      std::string_view new_key) {
    if (PlaceOf(file_.new_contents, now.new_line).attribute != "env") {
      return false;
    }
    bool names_new = false;
    bool missing = false;
    for (const std::string &source :
         CallSources(file_.new_contents, now.new_line)) {
      if (source.starts_with(":") || source.starts_with("//") ||
          source.starts_with("@")) {
        continue;
      }
      std::string path =
          package_.empty() ? source : absl::StrCat(package_, "/", source);
      auto text = texts_.find(path);
      if (text == texts_.end()) {
        wanted_.insert(path);
        missing = true;
      } else if (NamesWord(text->second, old_key)) {
        return false;
      } else if (NamesWord(text->second, new_key)) {
        names_new = true;
      }
    }
    return !missing && names_new;
  }

  const FileDiff &file_;
  const Texts &texts_;
  Wanted &wanted_;
  Resolver resolver_;
  std::string package_;
  bool relative_ok_;
};

// Marks in `mine` the pairs of one hunk (Matcher::Equivalent): each added
// line with the first removed line not yet paired that it says the same as.
void PairHunk(Matcher &matcher, const std::vector<DiffHunkLine> &lines,
              std::vector<bool> &mine) {
  std::vector<Shape> shapes;
  shapes.reserve(lines.size());
  for (const DiffHunkLine &line : lines) {
    shapes.push_back(matcher.ShapeOfLine(line));
  }
  // An entry that replaces a removed line is a change of value, not an
  // addition.
  bool any_removed = absl::c_any_of(
      lines, [](const DiffHunkLine &line) { return line.marker == '-'; });
  for (size_t added = 0; added < lines.size(); ++added) {
    if (lines[added].marker != '+') continue;
    for (size_t removed = 0; removed < lines.size(); ++removed) {
      if (lines[removed].marker != '-' || mine[removed] ||
          !matcher.Equivalent(lines[removed], shapes[removed], lines[added],
                              shapes[added])) {
        continue;
      }
      mine[removed] = true;
      mine[added] = true;
      break;
    }
    if (!mine[added] && !any_removed && matcher.PathAdded(lines[added])) {
      mine[added] = true;
    }
  }
}

// ---- Inputs that may only grow ------------------------------------------

// A `cmdline = ...` attribute of a test target (the kernel command line of a
// guest test), read whole whatever the lines it is split over: the literals
// joined, and the name expression of its target.
struct Cmdline {
  std::string value;
  std::string name;
};

// Whether `code`, the code of a cmdline's lines with literals blanked, is
// nothing but the attribute's name, `=`, brackets, `,`, `+` and literals:
// no variable, `%` or call stands in the value.
bool IsPlainCmdlineCode(std::string_view code) {
  std::string rest = absl::StrReplaceAll(code, {{"cmdline", ""}, {"\"\"", ""}});
  return rest.find_first_not_of(" \t=(),+") == std::string::npos;
}

// Whether the attribute that a line of `text` ends, at bracket `depth` (1 is
// the call's own level), is over: the depth is back at the call's and the
// line does not end in a `+`.
bool EndsAttribute(std::string_view text, int depth) {
  return depth <= 1 && !absl::StripTrailingAsciiWhitespace(text).ends_with('+');
}

// The state of the read of the `cmdline` of a call, line by line.
struct CmdlineScan {
  Cmdline cmdline;
  std::string code;
  size_t first = 0;
  int depth = 0;
  bool inside = false;

  // Reads line `at` (`text` its code from the call's opening, `line` its
  // literals); whether the attribute ends there.
  bool Feed(size_t at, const Code &line, std::string_view text) {
    if (!inside && depth == 1 && AssignedName(text) == "cmdline") {
      inside = true;
      first = at;
    }
    if (inside) {
      code += text;
      for (const std::string &s : line.strings) cmdline.value += s;
    }
    depth += BracketBalance(text);
    return inside && EndsAttribute(text, depth);
  }
};

// The `cmdline` attribute that holds line `number` (1-based) of `build`,
// or none when the call never closes after it or its value is not plain
// literals joined by `+`. The attribute is found from the call's opening,
// as the first `cmdline =` at the call's own level, and read to the line
// that ends it.
std::optional<Cmdline> CmdlineAt(const BuildLines &build, int number) {
  if (build.PlaceOf(number).attribute != "cmdline") return std::nullopt;
  const std::vector<Code> &codes = build.codes();
  std::pair<size_t, size_t> open = CallOpen(codes, number);
  CmdlineScan scan;
  for (size_t at = open.first; at < codes.size(); ++at) {
    const Code &line = codes[at];
    if (!scan.Feed(at, line, CallText(line, at, open))) continue;
    scan.cmdline.name = CallName(build, static_cast<int>(scan.first) + 1);
    return IsPlainCmdlineCode(scan.code) ? std::optional<Cmdline>(scan.cmdline)
                                         : std::nullopt;
  }
  return std::nullopt;
}

// A word of a cmdline value: its key, its text after `=` and whether it has
// one.
struct CmdlineWord {
  std::string key;
  std::string text = {};
  bool has_value = false;

  bool operator==(const CmdlineWord &) const = default;
};

// The words of a cmdline value in order; none when a key stands twice. The
// order is part of the value: the check does not parse the guests' readers.
std::optional<std::vector<CmdlineWord>> WordsOf(std::string_view value) {
  std::vector<CmdlineWord> words;
  absl::flat_hash_set<std::string> keys;
  for (std::string_view word :
       absl::StrSplit(value, absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
    size_t equals = word.find('=');
    CmdlineWord parsed{.key = std::string(word.substr(0, equals))};
    if (equals != std::string_view::npos) {
      parsed.text = std::string(word.substr(equals + 1));
      parsed.has_value = true;
    }
    if (!keys.insert(parsed.key).second) return std::nullopt;
    words.push_back(std::move(parsed));
  }
  return words;
}

// Whether `number` is a plain decimal integer a guest tool reads as it is:
// digits only, no leading zero (fsx's getnum reads one as octal) and at most
// INT32_MAX (fsstress reads -n with atoi into an int); its value in `value`.
bool IsPlainCount(std::string_view number, int32_t &value) {
  return !number.empty() &&
         number.find_first_not_of("0123456789") == std::string_view::npos &&
         (number == "0" || number.front() != '0') &&
         absl::SimpleAtoi(number, &value);
}

// Whether `to` is `from`, a plain count, made larger.
bool IsGrown(std::string_view from, std::string_view to) {
  int32_t before = 0;
  int32_t after = 0;
  return IsPlainCount(from, before) && IsPlainCount(to, after) &&
         after > before;
}

// Whether `element` is a name the guests read as one list element: letters,
// digits and `_ - . :`, no `=` or space that would make it a word of its own
// (fault_ace.sh and pynfs_runner.cc split the value at commas only).
bool IsListElement(std::string_view element) {
  return !element.empty() && std::ranges::all_of(element, [](char c) {
    return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_' ||
           c == '-' || c == '.' || c == ':';
  });
}

// Whether the comma-separated list `to` has every element of `from` (each as
// often as `from` has it): the list gains elements, loses none. An empty list
// or element means every case to the consumers, so a list with one is no list
// that gains.
bool IsGained(std::string_view from, std::string_view to) {
  absl::flat_hash_map<std::string_view, int> kept;
  for (std::string_view element : absl::StrSplit(to, ',')) {
    if (!IsListElement(element)) return false;
    ++kept[element];
  }
  for (std::string_view element : absl::StrSplit(from, ',')) {
    if (!IsListElement(element) || --kept[element] < 0) return false;
  }
  return true;
}

// Whether the value of a key changed from `from` to `to` in its table
// direction.
bool IsFreeChange(InputDirection direction, std::string_view from,
                  std::string_view to) {
  return direction == InputDirection::kGrows ? IsGrown(from, to)
                                             : IsGained(from, to);
}

// Whether cmdline value `to` is `from` with only values of keys of the table
// changed, each in its direction: the same words in the same order, none
// added, dropped or renamed, a key that stands twice no word to read.
bool InputsFree(std::string_view from, std::string_view to,
                const InputKeys &keys) {
  std::optional<std::vector<CmdlineWord>> before = WordsOf(from);
  std::optional<std::vector<CmdlineWord>> after = WordsOf(to);
  if (!before || !after || before->size() != after->size()) return false;
  for (size_t i = 0; i < before->size(); ++i) {
    const CmdlineWord &was = (*before)[i];
    const CmdlineWord &now = (*after)[i];
    if (was == now) continue;
    auto direction = keys.find(was.key);
    if (was.key != now.key || !was.has_value || !now.has_value ||
        direction == keys.end() ||
        !IsFreeChange(direction->second, was.text, now.text)) {
      return false;
    }
  }
  return true;
}

// The cmdline each line of `hunk` is in (an empty name for a line in none,
// or in one of no name that pairs), of the file `before` and `after`.
std::vector<Cmdline> HunkCmdlines(const BuildLines &before,
                                  const BuildLines &after,
                                  const DiffHunk &hunk) {
  std::vector<Cmdline> at;
  for (const DiffHunkLine &line : hunk.lines) {
    bool added = line.marker == '+';
    std::optional<Cmdline> cmdline = CmdlineAt(
        added ? after : before, added ? line.new_line : line.old_line);
    at.push_back(cmdline.value_or(Cmdline{}));
  }
  return at;
}

// Marks the lines of `lines` that are in the cmdline of the target `name`.
void MarkCmdlines(const std::vector<Cmdline> &at, std::string_view name,
                  std::vector<bool> &paired) {
  for (size_t k = 0; k < at.size(); ++k) {
    if (at[k].name == name) paired[k] = true;
  }
}

// Marks in `paired` the lines of each cmdline of a hunk that its target
// changes only in the free way (InputsFree).
void MarkFreeInputs(const FileDiff &file, const InputKeys &keys,
                    std::vector<std::vector<bool>> &paired) {
  BuildLines before(file.old_contents);
  BuildLines after(file.new_contents);
  for (size_t h = 0; h < file.hunks.size(); ++h) {
    const std::vector<DiffHunkLine> &lines = file.hunks[h].lines;
    std::vector<Cmdline> at = HunkCmdlines(before, after, file.hunks[h]);
    for (size_t i = 0; i < lines.size(); ++i) {
      for (size_t j = 0; j < lines.size(); ++j) {
        bool pair = lines[i].marker == '-' && lines[j].marker == '+' &&
                    !at[i].name.empty() && at[i].name == at[j].name;
        if (pair && InputsFree(at[i].value, at[j].value, keys)) {
          MarkCmdlines(at, at[i].name, paired[h]);
        }
      }
    }
  }
}

// For each line of each hunk of `file`, whether it is half of a pair that
// says the same: the removed and the added line.
std::vector<std::vector<bool>> SamePairs(const FileDiff &file,
                                         const Texts &texts, Wanted &wanted) {
  Matcher matcher(file, texts, wanted);
  std::vector<std::vector<bool>> paired;
  for (const DiffHunk &hunk : file.hunks) {
    PairHunk(matcher, hunk.lines,
             paired.emplace_back(hunk.lines.size(), false));
  }
  return paired;
}

}  // namespace

std::vector<std::string> SameTargetFiles(const FileDiff &file,
                                         const FileTexts &texts) {
  Wanted wanted;
  SamePairs(file, texts, wanted);
  std::vector<std::string> paths(wanted.begin(), wanted.end());
  absl::c_sort(paths);
  return paths;
}

void DropSameTarget(FileDiff &file, const FileTexts &texts,
                    const InputKeys &keys) {
  Wanted wanted;
  std::vector<std::vector<bool>> paired = SamePairs(file, texts, wanted);
  MarkFreeInputs(file, keys, paired);
  for (size_t h = 0; h < file.hunks.size(); ++h) {
    std::vector<DiffHunkLine> kept;
    for (size_t i = 0; i < file.hunks[h].lines.size(); ++i) {
      if (!paired[h][i]) kept.push_back(std::move(file.hunks[h].lines[i]));
    }
    file.hunks[h].lines = std::move(kept);
  }
}

InputKeys InputKeysOf(std::span<const InputKey> entries) {
  InputKeys keys;
  for (const InputKey &entry : entries) {
    keys.emplace(std::string(entry.key), entry.direction);
  }
  return keys;
}

namespace {

// The identifiers followed by `(` in `code`, a `native.` or other qualifier, a
// `native.` or other qualifier dropped.
std::vector<std::string> CalledNames(std::string_view code) {
  std::vector<std::string> names;
  size_t i = 0;
  while (i < code.size()) {
    size_t start = i;
    while (i < code.size() &&
           (absl::ascii_isalnum(static_cast<unsigned char>(code[i])) ||
            code[i] == '_')) {
      ++i;
    }
    if (i == start) {
      ++i;
    } else if (i < code.size() && code[i] == '(') {
      names.emplace_back(code.substr(start, i - start));
    }
  }
  return names;
}

// What one .bzl file says: the calls of each `def` and the load aliases.
struct BzlFile {
  absl::flat_hash_map<std::string, std::vector<std::string>> defs;
  absl::flat_hash_map<std::string, std::string> aliases;
};

// The `alias = "original"` pairs of a line of a `load(` statement.
void ReadAliases(std::string_view line, BzlFile &file) {
  for (std::string_view piece : absl::StrSplit(line, ',')) {
    size_t eq = piece.find('=');
    size_t open = piece.find_first_of("\"'");
    size_t close = piece.find_last_of("\"'");
    if (eq == std::string_view::npos || open == std::string_view::npos ||
        close <= open || open < eq) {
      continue;
    }
    file.aliases[std::string(absl::StripAsciiWhitespace(piece.substr(0, eq)))] =
        std::string(piece.substr(open + 1, close - open - 1));
  }
}

BzlFile ReadBzl(std::string_view text) {
  BzlFile file;
  std::string current;  // the def whose block the line is in
  bool in_load = false;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    bool top_level =
        !line.empty() &&
        !absl::ascii_isspace(static_cast<unsigned char>(line[0])) &&
        line[0] != ')' && line[0] != '#';
    if (in_load) {
      ReadAliases(line, file);
      in_load = !absl::StrContains(Strip(line).text, ')');
      continue;
    }
    if (line.starts_with("load(")) {
      ReadAliases(line, file);
      in_load = !absl::StrContains(Strip(line).text, ')');
      continue;
    }
    std::string_view rest = line;
    if (absl::ConsumePrefix(&rest, "def ")) {
      current = std::string(rest.substr(0, rest.find('(')));
      file.defs[current];
      continue;
    }
    if (top_level) current.clear();
    if (current.empty()) continue;
    for (std::string &name : CalledNames(Strip(line).text)) {
      file.defs[current].push_back(std::move(name));
    }
  }
  return file;
}

// Marks as judged each def of `files` that calls a judged name, and each
// alias of a judged name; whether any was added.
bool MarkJudged(const std::vector<BzlFile> &files,
                absl::flat_hash_set<std::string> &judged) {
  auto is_judged = [&](const std::string &name) {
    return name.ends_with("_test") || judged.contains(name);
  };
  bool changed = false;
  for (const BzlFile &file : files) {
    for (const auto &[name, calls] : file.defs) {
      if (absl::c_any_of(calls, is_judged)) {
        changed |= judged.insert(name).second;
      }
    }
    for (const auto &[alias, original] : file.aliases) {
      if (judged.contains(original)) changed |= judged.insert(alias).second;
    }
  }
  return changed;
}

}  // namespace

absl::flat_hash_set<std::string> JudgedMacros(
    const std::vector<std::string> &bzl_texts) {
  std::vector<BzlFile> files;
  absl::flat_hash_set<std::string> judged;
  for (const std::string &text : bzl_texts) {
    files.push_back(ReadBzl(text));
    for (const auto &[alias, original] : files.back().aliases) {
      if (original.ends_with("_test")) judged.insert(alias);
    }
  }
  while (MarkJudged(files, judged)) {
  }
  return judged;
}

}  // namespace dcfs
