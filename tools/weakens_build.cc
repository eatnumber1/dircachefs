// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens_build.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "tools/weakens.h"

namespace dcfs::weakens {
namespace {

// The rule: in a test rule, a removed element of `srcs` or `data` (a case or
// the data a test checks) not added back, an added tag, compatibility
// constraint, arg, env entry, copt or define, and a shard_count line (the
// test may leave the gate or check less) are findings; a change of the wiring
// (`deps`, `hdrs`, `visibility`, `linkopts`, or an element added to `srcs` or
// `data`) is not.
constexpr std::string_view kWiring[] = {"deps", "hdrs", "visibility",
                                        "linkopts"};

// A line cut to its code: string literals kept as `"..."` with their
// contents, comments gone.
struct Code {
  std::string text;                  // the code, each literal's body blanked
  std::vector<std::string> strings;  // the literals' bodies, in order
};

Code Strip(std::string_view line) {
  Code code;
  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (c == '#') break;
    if (c != '"' && c != '\'') {
      code.text += c;
      continue;
    }
    size_t end = line.find(c, i + 1);
    if (end == std::string_view::npos) end = line.size();
    code.strings.emplace_back(line.substr(i + 1, end - i - 1));
    code.text += "\"\"";
    i = end;
  }
  return code;
}

// The `name` of a line that starts `name = `, or none.
std::optional<std::string> AssignedName(std::string_view code) {
  code = absl::StripLeadingAsciiWhitespace(code);
  size_t end = 0;
  while (end < code.size() &&
         (absl::ascii_isalnum(code[end]) || code[end] == '_')) {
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
         (absl::ascii_isalnum(code[end]) || code[end] == '_')) {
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

// The text of each bracket open at the start of line `number` (1-based), up
// to its opening bracket, innermost first: the lines above it walked up.
std::vector<std::string> OpenBrackets(
    const std::vector<std::string_view> &lines, int number) {
  std::vector<std::string> openers;
  int balance = 0;
  for (int at = number - 2; at >= 0; --at) {
    Code code = Strip(lines[at]);
    for (size_t i = code.text.size(); i-- > 0;) {
      char c = code.text[i];
      if (c == ')' || c == ']' || c == '}') {
        ++balance;
      } else if ((c == '(' || c == '[' || c == '{') && balance > 0) {
        --balance;
      } else if (c == '(' || c == '[' || c == '{') {
        openers.push_back(code.text.substr(0, i + 1));
      }
    }
  }
  return openers;
}

// The place of line `number` (1-based) of `contents`: its own `attribute =`,
// else the one whose brackets hold it (the call's child), and the call that
// is the outermost open bracket.
Place PlaceOf(std::string_view contents, int number) {
  std::vector<std::string_view> lines = absl::StrSplit(contents, '\n');
  Place place;
  if (number < 1 || static_cast<size_t>(number) > lines.size()) return place;
  Code own = Strip(lines[number - 1]);
  std::optional<std::string> attribute = AssignedName(own.text);
  std::vector<std::string> openers = OpenBrackets(lines, number);
  std::optional<std::string> macro =
      CalledMacro(openers.empty() ? own.text : openers.back());
  if (!attribute && !openers.empty()) {
    attribute = AssignedName(openers.size() >= 2 ? openers[openers.size() - 2]
                                                 : openers.front());
  }
  place.attribute = attribute.value_or("");
  place.macro = macro.value_or("");
  return place;
}

// The 0-based index of the line that opens the call holding line `number`
// (1-based) of `lines`: the outermost bracket open at its start, else the
// line itself.
size_t CallStart(const std::vector<std::string_view> &lines, int number) {
  size_t start = static_cast<size_t>(number - 1);
  int balance = 0;
  for (int at = number - 2; at >= 0; --at) {
    Code code = Strip(lines[at]);
    for (size_t i = code.text.size(); i-- > 0;) {
      char c = code.text[i];
      if (c == ')' || c == ']' || c == '}') {
        ++balance;
      } else if ((c == '(' || c == '[' || c == '{') && balance > 0) {
        --balance;
      } else if (c == '(' || c == '[' || c == '{') {
        start = static_cast<size_t>(at);
      }
    }
  }
  return start;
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

// The `name = "..."` of the call that holds line `number` (1-based) of
// `contents`: the first such line from the call's start to the line that
// closes its bracket, or empty (a call with no name of its own).
std::string CallName(std::string_view contents, int number) {
  std::vector<std::string_view> lines = absl::StrSplit(contents, '\n');
  if (number < 1 || static_cast<size_t>(number) > lines.size()) return "";
  int depth = 0;
  for (size_t at = CallStart(lines, number); at < lines.size(); ++at) {
    Code code = Strip(lines[at]);
    if (depth == 1 && AssignedName(code.text) == "name" &&
        !code.strings.empty()) {
      return code.strings.front();
    }
    depth += BracketBalance(code.text);
    if (depth <= 0) break;
  }
  return "";
}

// Whether the added line `number` of `file` is in a call whose name no call
// of the old file has: a new target, which weakens no test. Known limit: a
// renamed target is new too.
bool IsInNewTarget(const FileDiff &file, int number) {
  std::string name = CallName(file.new_contents, number);
  if (name.empty()) return false;
  for (std::string_view line : absl::StrSplit(file.old_contents, '\n')) {
    Code code = Strip(line);
    if (AssignedName(code.text) == "name" && !code.strings.empty() &&
        code.strings.front() == name) {
      return false;
    }
  }
  return true;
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

// The literals of the lines of `file` with `marker`.
std::vector<std::string> LiteralsOf(const FileDiff &file, char marker) {
  std::vector<std::string> all;
  for (const Hunk &hunk : file.hunks) {
    for (const HunkLine &line : hunk.lines) {
      if (line.marker != marker) continue;
      for (std::string &s : Strip(line.text).strings) {
        all.push_back(std::move(s));
      }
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
// from the file, narrows what the test runs or checks, or takes it out of the
// gate.
bool IsJudgedAddition(const Place &place, const std::string &literal,
                      const std::vector<std::string> &removed) {
  std::string_view attribute = place.attribute;
  if (Contains(removed, literal)) return false;
  if (IsExclusionList(place)) return true;
  return attribute == "tags" || attribute == "target_compatible_with" ||
         attribute == "exec_compatible_with" || attribute == "args" ||
         attribute == "env" || attribute == "copts" || attribute == "defines";
}

// Whether `literal`, removed from `attribute` of a test rule and not added
// back to the file, drops a case or the data a test checks.
bool IsJudgedRemoval(std::string_view attribute, const std::string &literal,
                     const std::vector<std::string> &added) {
  return !Contains(added, literal) &&
         (attribute == "srcs" || attribute == "data");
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
// to the file, drops a case, data or a scheduled test.
bool IsJudgedRemovalAt(const Place &place, const std::string &literal,
                       const std::vector<std::string> &added) {
  if (IsSuiteTests(place)) return !Contains(added, literal);
  return IsJudgedRemoval(place.attribute, literal, added);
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

// The findings of the changed line `line`; `other` holds the literals of the
// diff's other side (added back, or removed).
void LineFindings(const FileDiff &file, const HunkLine &line,
                  const absl::flat_hash_set<std::string> &macros,
                  const std::vector<std::string> &other,
                  std::vector<Finding> &findings) {
  bool is_added = line.marker == '+';
  int number = is_added ? line.new_line : line.old_line;
  Place place =
      PlaceOf(is_added ? file.new_contents : file.old_contents, number);
  if (!IsJudgedPlace(place, macros, is_added)) return;
  std::vector<std::string> literals = LineLiterals(place, line.text);
  if (place.attribute == "shard_count") literals = {""};
  for (const std::string &literal : literals) {
    if (place.attribute != "shard_count" &&
        !(is_added ? IsJudgedAddition(place, literal, other)
                   : IsJudgedRemovalAt(place, literal, other))) {
      continue;
    }
    findings.push_back(Finding{
        .kind = FindingKind::kChangedValue,
        .file = file.path,
        .line = number,
        .old_text = is_added ? "" : line.text,
        .new_text = is_added ? line.text : "",
    });
    return;  // one finding per line
  }
}

}  // namespace

bool IsWiringLine(const FileDiff &file, const HunkLine &line) {
  std::string_view contents =
      line.marker == '+' ? file.new_contents : file.old_contents;
  int number = line.marker == '+' ? line.new_line : line.old_line;
  Place place = PlaceOf(contents, number);
  return absl::c_linear_search(kWiring, place.attribute) ||
         place.attribute == "srcs" || place.attribute == "data";
}

std::vector<Finding> BuildFindings(
    const FileDiff &file, const absl::flat_hash_set<std::string> &macros) {
  std::vector<std::string> removed = LiteralsOf(file, '-');
  std::vector<std::string> added = LiteralsOf(file, '+');
  std::vector<Finding> findings;
  for (const Hunk &hunk : file.hunks) {
    for (const HunkLine &line : hunk.lines) {
      if (line.marker != '-' && line.marker != '+') continue;
      // An addition to a new target weakens no test.
      if (line.marker == '+' && IsInNewTarget(file, line.new_line)) continue;
      LineFindings(file, line, macros, line.marker == '+' ? removed : added,
                   findings);
    }
  }
  return findings;
}

namespace {

// The identifiers followed by `(` in `code`, a `native.` or other qualifier
// dropped.
std::vector<std::string> CalledNames(std::string_view code) {
  std::vector<std::string> names;
  size_t i = 0;
  while (i < code.size()) {
    size_t start = i;
    while (i < code.size() &&
           (absl::ascii_isalnum(code[i]) || code[i] == '_')) {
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
    bool top_level = !line.empty() && !absl::ascii_isspace(line[0]) &&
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

}  // namespace dcfs::weakens
