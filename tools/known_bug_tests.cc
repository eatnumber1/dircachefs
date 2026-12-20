// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/known_bug_tests.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "tools/guest_test_graph.h"
#include "tools/refusal.h"

namespace dcfs {

namespace {

constexpr std::string_view kModelOnly = "model-only:";
constexpr std::string_view kLimitation = "limitation:";
constexpr std::string_view kFormalPrefix = "//formal:known_bug_";
constexpr std::string_view kTestSuffix = "_test";

struct Test {
  std::string label;
  std::string test_case;  // `Suite.Case`, or empty
};

enum class Kind { kTests, kLimitation, kUnmapped };

struct Row {
  int line = 0;
  std::string bug;
  Kind kind = Kind::kTests;
  std::vector<Test> tests;
  std::string followup;  // a limitation's `Fnnnn`
};

// "formal/known_bug_tests.txt line N " and the rest of the sentence.
Phrase At(int line, const Phrase &rest) {
  return Phrase("formal/known_bug_tests.txt line ", line, " ", rest.text());
}

void Refuse(std::vector<Refusal> *problems, const Phrase &what,
            const Phrase &fix) {
  problems->emplace_back(what, fix, Rule("formal/known_bug_tests.txt"));
}

bool IsFollowupId(std::string_view id) {
  return id.size() > 1 && id.front() == 'F' &&
         absl::c_all_of(id.substr(1), [](char c) {
           return absl::ascii_isdigit(static_cast<unsigned char>(c));
         });
}

bool IsReason(std::string_view field) {
  return absl::StartsWith(field, kModelOnly) ||
         absl::StartsWith(field, kLimitation);
}

// The tests of a row's fields; a refusal for a field that is not one.
std::optional<std::vector<Test>> ParseTests(
    int line, const std::vector<std::string> &fields,
    std::vector<Refusal> *problems) {
  std::vector<Test> tests;
  for (const std::string &field : fields) {
    std::vector<std::string> words =
        absl::StrSplit(field, ' ', absl::SkipEmpty());
    if (words.size() > 2 || !absl::StartsWith(words.front(), "//")) {
      Refuse(problems,
             At(line, Phrase("has the field `", field,
                             "`, which is not `//target` or `//target "
                             "Suite.Case`")),
             Phrase("separate the tests of a row with ` | `"));
      return std::nullopt;
    }
    tests.push_back({.label = words.front(),
                     .test_case = words.size() == 2 ? words[1] : ""});
  }
  return tests;
}

// The row of an `unmapped: BUG` line.
std::optional<Row> ParseUnmapped(int line, std::string_view text,
                                 std::vector<Refusal> *problems) {
  Row row{.line = line, .kind = Kind::kUnmapped};
  row.bug = std::string(absl::StripAsciiWhitespace(text));
  if (row.bug.empty()) {
    Refuse(problems, At(line, Phrase("says `unmapped:` with no bug")),
           Phrase("name the bug, or delete the line"));
    return std::nullopt;
  }
  return row;
}

// A model-only claim is a line of its own list, which only shrinks, so that
// each new one carries a `Grows:` trailer a reader judges.
void RefuseModelOnlyHere(const Row &row, std::vector<Refusal> *problems) {
  Refuse(problems,
         At(row.line, Phrase("says `model-only:` for ", row.bug,
                             ", which this file does not take")),
         Phrase("move it to formal/known_bug_model_only.txt as `", row.bug,
                " | WHY`, a new line of a list that only shrinks: it needs a "
                "`Grows:` trailer that a reader judges"));
}

// The row of a `BUG | limitation: Fnnnn` line (or a refused `model-only:`),
// from the one field after the bug.
std::optional<Row> ParseReason(Row row, std::string_view field,
                               std::vector<Refusal> *problems) {
  if (absl::ConsumePrefix(&field, kModelOnly)) {
    RefuseModelOnlyHere(row, problems);
    return std::nullopt;
  }
  absl::ConsumePrefix(&field, kLimitation);
  row.kind = Kind::kLimitation;
  row.followup = std::string(absl::StripAsciiWhitespace(field));
  if (!IsFollowupId(row.followup)) {
    Refuse(problems,
           At(row.line, Phrase("says `limitation: ", row.followup,
                               "`, which names no row")),
           Phrase("write `limitation: Fnnnn`"));
    return std::nullopt;
  }
  return row;
}

// The row of a line with a bug and its `|`-separated fields (the first is the
// bug), or a refusal for what is not of the form.
std::optional<Row> ParseRow(int line, std::string_view text,
                            std::vector<Refusal> *problems) {
  if (absl::ConsumePrefix(&text, kKnownBugUnmappedPrefix)) {
    return ParseUnmapped(line, text, problems);
  }
  std::vector<std::string> fields;
  for (std::string_view field : absl::StrSplit(text, '|')) {
    fields.emplace_back(absl::StripAsciiWhitespace(field));
  }
  Row row{.line = line, .bug = fields.front()};
  fields.erase(fields.begin());
  if (fields.empty() || absl::c_linear_search(fields, "")) {
    Refuse(problems,
           At(line, Phrase("has no test, reason or limitation after the "
                           "bug")),
           Phrase("write `", row.bug, " | //target Suite.Case` or `", row.bug,
                  " | limitation: Fnnnn`, or the line `", row.bug,
                  " | WHY` in formal/known_bug_model_only.txt or, for an old "
                  "bug, `unmapped: ",
                  row.bug, "`"));
    return std::nullopt;
  }
  if (fields.size() > 1 && absl::c_any_of(fields, IsReason)) {
    Refuse(problems,
           At(line, Phrase("mixes a `model-only:` or `limitation:` with "
                           "other fields")),
           Phrase("a row is tests, or one reason, or one limitation"));
    return std::nullopt;
  }
  if (IsReason(fields.front())) {
    return ParseReason(std::move(row), fields.front(), problems);
  }
  std::optional<std::vector<Test>> tests = ParseTests(line, fields, problems);
  if (!tests.has_value()) return std::nullopt;
  row.tests = *std::move(tests);
  return row;
}

// The cases of the sources of a test rule.
std::set<std::string> CasesOf(
    const GuestRule &rule,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        source_text) {
  std::set<std::string> cases;
  for (const std::string &src : rule.srcs) {
    if (!absl::EndsWith(src, ".cc")) continue;
    std::optional<std::string> text = source_text(src);
    if (text.has_value()) cases.merge(GtestCases(*text));
  }
  return cases;
}

void JudgeTest(
    const Row &row, const Test &test,
    const std::map<std::string, GuestRule> &rules,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        source_text,
    std::vector<Refusal> *problems) {
  auto found = rules.find(test.label);
  if (found == rules.end() || !absl::EndsWith(found->second.kind, "_test")) {
    Refuse(problems,
           At(row.line,
              Phrase("names ", test.label, ", which is not a test target")),
           Phrase("name the test target that fails (a rule of kind "
                  "`*_test`), spelled as its label"));
    return;
  }
  if (absl::c_linear_search(found->second.tags, "manual")) {
    Refuse(problems,
           At(row.line, Phrase("names ", test.label,
                               ", which is tagged manual, so the gate never "
                               "runs it")),
           Phrase("name a test that runs when a change lands (not tagged "
                  "manual)"));
    return;
  }
  std::set<std::string> cases = CasesOf(found->second, source_text);
  if (test.test_case.empty()) {
    if (!cases.empty()) {
      Refuse(problems,
             At(row.line, Phrase("names ", test.label,
                                 " with no case, but it has ", cases.size(),
                                 " gtest cases, so naming it alone claims "
                                 "that any of them fails")),
             Phrase("name the case that fails, `", test.label,
                    " Suite.Case`; a target with no gtest cases (a guest "
                    "shell test) is named alone"));
    }
    return;
  }
  if (cases.contains(test.test_case)) return;
  Refuse(
      problems,
      At(row.line, Phrase("names the case ", test.test_case, " of ", test.label,
                          ", which is not a TEST, TEST_F or TEST_P of its "
                          "sources")),
      Phrase("spell the case as Suite.Case, as the source defines it",
             cases.empty() ? ", or name the target alone if it is a "
                             "guest test"
                           : ""));
}

void JudgeLimitation(
    const Row &row,
    absl::FunctionRef<std::optional<std::string>(const std::string &)> row_text,
    std::vector<Refusal> *problems) {
  std::optional<std::string> text = row_text(row.followup);
  if (!text.has_value()) {
    Refuse(problems,
           At(row.line, Phrase("names the row ", row.followup,
                               " as a limitation, but it has no file "
                               "docs/plan/followups/",
                               row.followup, ".tsv")),
           Phrase("name the open row that records the limitation (ls "
                  "docs/plan/followups/)"));
    return;
  }
  FollowupState state = FollowupStateOf(*text);
  if (state.row == FollowupRow::kOpen) return;
  if (state.row == FollowupRow::kNoState) {
    Refuse(problems,
           At(row.line, Phrase("names the row ", row.followup,
                               " as a limitation, but its file states no "
                               "state")),
           Phrase("give the row's file its state in the sixth field (open "
                  "or closed), or name another row"));
    return;
  }
  if (state.row == FollowupRow::kUnknown) {
    Refuse(
        problems,
        At(row.line, Phrase("names the row ", row.followup,
                            " as a limitation, but its state `", state.status,
                            "` is not one the check knows "
                            "(tools/known_bug_tests.cc lists them)")),
        Phrase("give the row one of the listed states, or add the new "
               "one to FollowupStateOf with whether it is open"));
    return;
  }
  Refuse(problems,
         At(row.line, Phrase("names the row ", row.followup,
                             " as a limitation, but it is closed")),
         Phrase("name the open row that records the limitation, or map the "
                "bug to a test, or move it to "
                "formal/known_bug_model_only.txt"));
}

}  // namespace

std::string KnownBugName(std::string_view label) {
  if (!absl::ConsumePrefix(&label, kFormalPrefix) ||
      !absl::ConsumeSuffix(&label, kTestSuffix)) {
    return "";
  }
  return std::string(label);
}

namespace {

// The identifier at the start of `rest` (after any white space), which it
// consumes.
std::string_view ConsumeWord(std::string_view *rest) {
  constexpr std::string_view kWordChars =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
  *rest = absl::StripLeadingAsciiWhitespace(*rest);
  std::string_view found = rest->substr(0, rest->find_first_not_of(kWordChars));
  rest->remove_prefix(found.size());
  return found;
}

// The case a line that starts with a test macro defines, from the text after
// the macro's `(`; empty if it is not of the form `Suite, Case`.
std::string CaseAfterMacro(std::string_view rest) {
  std::string_view suite = ConsumeWord(&rest);
  rest = absl::StripLeadingAsciiWhitespace(rest);
  if (suite.empty() || !absl::ConsumePrefix(&rest, ",")) return "";
  std::string_view name = ConsumeWord(&rest);
  return name.empty() ? "" : absl::StrCat(suite, ".", name);
}

// The preprocessor directive of a line (`if`, `endif`, ...) and what follows
// it; empty if the line is no directive.
std::string_view DirectiveOf(std::string_view head, std::string_view *after) {
  if (!absl::ConsumePrefix(&head, "#")) return "";
  head = absl::StripLeadingAsciiWhitespace(head);
  size_t length = 0;
  while (length < head.size() &&
         absl::ascii_isalpha(static_cast<unsigned char>(head[length]))) {
    ++length;
  }
  *after = absl::StripAsciiWhitespace(head.substr(length));
  return head.substr(0, length);
}

// Whether the directive starts a conditional, and whether it is `#if 0`.
bool OpensConditional(std::string_view directive) {
  return directive == "if" || directive == "ifdef" || directive == "ifndef";
}

bool IsIfZero(std::string_view directive, std::string_view after) {
  return directive == "if" && absl::ConsumePrefix(&after, "0") &&
         (after.empty() ||
          !absl::ascii_isalnum(static_cast<unsigned char>(after.front())));
}

// The lexer's known limits, none of which occurs in the tree; if one bites,
// list the cases with the binary's --gtest_list_tests instead. Comments are
// not tracked inside an `#if 0` arm, so `/* old`, `#endif`, `*/` ends the arm
// early; an `#if 1 ... #else`, `#elif 0` or `#if false` arm is read as
// enabled (or, for `#else`, as the next arm); `u'"'` and `L'"'` read as an
// apostrophe, then a string.
// Where the preprocessor and the lexer are across lines: inside an `#if 0`
// arm (the depth of conditionals in it), inside a /* */ comment, inside a raw
// string (the text that ends it, `)delimiter"`).
struct LexState {
  int disabled = 0;
  bool in_comment = false;
  std::string raw_end;
};

// The position after the closing `quote` of a literal whose body starts at
// `at`, or the end of the line (an unterminated literal ends there).
size_t EndOfLiteral(std::string_view line, size_t at, char quote) {
  while (at < line.size() && line[at] != quote) {
    at += line[at] == '\\' ? 2 : 1;
  }
  return std::min(at + 1, line.size());
}

// What a raw string opened at line[at] (the quote after R) does: the
// position after its end if the line ends it, else the end of the line with
// the ending in `state`.
size_t PastRawString(std::string_view line, size_t at, LexState *state) {
  size_t open = line.find('(', at);
  if (open == std::string_view::npos) return EndOfLiteral(line, at + 1, '"');
  state->raw_end = absl::StrCat(")", line.substr(at + 1, open - at - 1), "\"");
  size_t close = line.find(state->raw_end, open);
  if (close == std::string_view::npos) return line.size();
  size_t after = close + state->raw_end.size();
  state->raw_end.clear();
  return after;
}

// The position after the token of the code at `at`, appending to `kept` what
// is code: a comment, the contents of a literal and the rest of a line
// comment are not.
size_t PastToken(std::string_view line, size_t at, LexState *state,
                 std::string *kept) {
  std::string_view here = line.substr(at);
  if (absl::StartsWith(here, "//")) return line.size();
  if (absl::StartsWith(here, "/*")) {
    state->in_comment = true;
    return at + 2;
  }
  if (line[at] == '"') {
    return at > 0 && line[at - 1] == 'R' ? PastRawString(line, at, state)
                                         : EndOfLiteral(line, at + 1, '"');
  }
  bool apostrophe = at > 0 && absl::ascii_isalnum(static_cast<unsigned char>(
                                  line[at - 1]));  // 1'000, not 'x'
  if (line[at] == '\'' && !apostrophe) return EndOfLiteral(line, at + 1, '\'');
  kept->push_back(line[at]);
  return at + 1;
}

// `line` without its comments and the contents of its literals.
std::string CodeOf(std::string_view line, LexState *state) {
  std::string kept;
  size_t at = 0;
  while (at < line.size()) {
    std::string_view rest = line.substr(at);
    std::string ends = state->in_comment ? "*/" : state->raw_end;
    if (ends.empty()) {
      at = PastToken(line, at, state, &kept);
      continue;
    }
    size_t close = rest.find(ends);
    if (close == std::string_view::npos) break;
    at += close + ends.size();
    state->in_comment = false;
    state->raw_end.clear();
  }
  return kept;
}

// The depth of conditionals inside an `#if 0` arm after a line with this
// directive; 0 when the arm ends.
int DepthAfter(int depth, std::string_view directive) {
  if (OpensConditional(directive)) return depth + 1;
  if (directive == "endif") return depth - 1;
  bool next_arm = directive == "else" || directive == "elif";
  return depth == 1 && next_arm ? 0 : depth;
}

// Whether the line is in an `#if 0` arm (and not the one that ends it), by
// the directives of the lines of code (not of a comment or a raw string).
bool InDisabledArm(std::string_view line, LexState *state) {
  if (state->in_comment || !state->raw_end.empty()) return false;
  std::string_view after;
  std::string_view directive =
      DirectiveOf(absl::StripLeadingAsciiWhitespace(line), &after);
  if (state->disabled > 0) {
    state->disabled = DepthAfter(state->disabled, directive);
    return state->disabled > 0;
  }
  state->disabled = IsIfZero(directive, after) ? 1 : 0;
  return state->disabled > 0;
}

// The source without what the compiler does not read: the lines of an
// `#if 0` arm (to its `#else`, `#elif` or `#endif`), comments, and the
// contents of string and character literals. The line breaks stay, and the
// text ends with one.
std::string EnabledText(std::string_view source) {
  std::string out;
  LexState state;
  for (std::string_view line : absl::StrSplit(source, '\n')) {
    if (!InDisabledArm(line, &state)) out.append(CodeOf(line, &state));
    out.push_back('\n');
  }
  return out;
}

// Whether `rest` starts with TEST(, TEST_F( or TEST_P(, which it consumes.
bool ConsumeTestMacro(std::string_view *rest) {
  if (!absl::ConsumePrefix(rest, "TEST")) return false;
  if (!absl::ConsumePrefix(rest, "_F")) absl::ConsumePrefix(rest, "_P");
  return absl::ConsumePrefix(rest, "(");
}

// The lines of formal/known_bug_model_only.txt (`BUG | WHY`) judged as rows:
// the bug is a known bug, has no row in the other file, and gives a reason.
void JudgeModelOnly(std::string_view text, const std::set<std::string> &bugs,
                    std::set<std::string> *seen,
                    std::vector<Refusal> *problems) {
  int line = 0;
  for (std::string_view raw : absl::StrSplit(text, '\n')) {
    ++line;
    std::string_view row = absl::StripAsciiWhitespace(raw);
    if (row.empty() || row.front() == '#') continue;
    std::vector<std::string_view> fields = absl::StrSplit(row, '|');
    std::string_view bug = absl::StripAsciiWhitespace(fields.front());
    std::string_view why =
        fields.size() == 2 ? absl::StripAsciiWhitespace(fields[1]) : "";
    Rule rule("formal/known_bug_model_only.txt");
    auto refuse = [&](const Phrase &what, const Phrase &fix) {
      problems->emplace_back(what, fix, rule);
    };
    if (why.empty()) {
      seen->insert(std::string(bug));  // as for a malformed row of the table
      refuse(Phrase("formal/known_bug_model_only.txt line ", line, " `", row,
                    "` is not of the form `BUG | WHY`"),
             Phrase("say why ", bug, " has no code counterpart after a `|`"));
    } else if (!bugs.contains(std::string(bug))) {
      refuse(Phrase("formal/known_bug_model_only.txt line ", line, " is for ",
                    bug, ", which is no known bug of the model"),
             Phrase("delete the line, or rename it to the known bug it is "
                    "for"));
    } else if (!seen->insert(std::string(bug)).second) {
      refuse(
          Phrase("formal/known_bug_model_only.txt line ", line, " is for ", bug,
                 ", which has a row in formal/known_bug_tests.txt or "
                 "another line here"),
          Phrase("keep one: a bug is mapped to tests, or limited, or "
                 "model-only"));
    }
  }
}

// The refusals for the row of one line, if it is of the table.
void JudgeRow(
    const Row &row, const std::set<std::string> &bugs,
    std::set<std::string> *seen, const std::map<std::string, GuestRule> &rules,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        source_text,
    absl::FunctionRef<std::optional<std::string>(const std::string &)> row_text,
    std::vector<Refusal> *problems) {
  if (!seen->insert(row.bug).second) {
    Refuse(problems, At(row.line, Phrase("is a second row for ", row.bug)),
           Phrase("delete one of the rows of ", row.bug));
  } else if (!bugs.contains(row.bug)) {
    Refuse(problems,
           At(row.line, Phrase("is a row for ", row.bug,
                               ", which is no known bug of the model")),
           Phrase("delete the row, or rename it to the known bug it is for "
                  "(//formal:known_bug_NAME_test is the bug NAME)"));
  } else if (row.kind == Kind::kLimitation) {
    JudgeLimitation(row, row_text, problems);
  } else {
    for (const Test &test : row.tests) {
      JudgeTest(row, test, rules, source_text, problems);
    }
  }
}

}  // namespace

FollowupState FollowupStateOf(std::string_view row_text) {
  constexpr size_t kStateField = 5;
  // The states in use, by the first words of the status. Open: not done
  // (`; open until` is how a plan row says so after a note); closed: done with,
  // one way or another.
  constexpr std::string_view kOpen[] = {"open",        "reopened", "held",
                                        "in progress", "standing", "shelved"};
  constexpr std::string_view kClosed[] = {
      "closed",   "done",      "deleted", "superseded", "moot",
      "obsolete", "answered",  "void",    "merged",     "landed",
      "measured", "duplicate", "dropped", "approved"};
  std::vector<std::string_view> fields = absl::StrSplit(row_text, '\t');
  std::string_view status =
      fields.size() > kStateField
          ? absl::StripAsciiWhitespace(fields[kStateField])
          : "";
  FollowupState state{.row = FollowupRow::kUnknown,
                      .status = std::string(status)};
  if (status.empty()) {
    state.row = FollowupRow::kNoState;
  } else if (absl::StrContains(status, "; open until") ||
             absl::c_any_of(kOpen, [status](std::string_view word) {
               return absl::StartsWith(status, word);
             })) {
    state.row = FollowupRow::kOpen;
  } else if (absl::c_any_of(kClosed, [status](std::string_view word) {
               return absl::StartsWith(status, word);
             })) {
    state.row = FollowupRow::kClosed;
  }
  return state;
}

namespace {

// Whether the rule is a test whose label is `//formal...:known_bug_...`.
bool IsFormalKnownBug(std::string_view label, const GuestRule &rule) {
  if (!absl::EndsWith(rule.kind, "_test")) return false;
  if (!absl::ConsumePrefix(&label, "//formal")) return false;
  size_t colon = label.find(':');
  if (colon == std::string_view::npos) return false;
  bool in_formal = colon == 0 || label.front() == '/';
  return in_formal && absl::StartsWith(label.substr(colon + 1), "known_bug_");
}

}  // namespace

std::set<std::string> DeclaredKnownBugs(
    const std::map<std::string, GuestRule> &rules) {
  std::set<std::string> declared;
  for (const auto &[label, rule] : rules) {
    if (!IsFormalKnownBug(label, rule)) continue;
    std::string name = KnownBugName(label);
    declared.insert(name.empty() ? label : name);
  }
  return declared;
}

std::vector<Refusal> UnlistedKnownBugProblems(
    const std::set<std::string> &declared,
    const std::set<std::string> &listed) {
  std::vector<Refusal> problems;
  for (const std::string &bug : declared) {
    if (listed.contains(bug)) continue;
    Refuse(&problems,
           Phrase("the known bug ", bug,
                  " is a test of //formal that //formal:tlc_runs does not "
                  "list, so the table would never ask for its row"),
           Phrase("declare it with tlc_test above the tlc_runs suite in "
                  "formal/BUILD.bazel, in //formal and not a subpackage, so "
                  "the suite lists it"));
  }
  return problems;
}

std::set<std::string> GtestCases(std::string_view source) {
  std::string enabled_text = EnabledText(source);
  source = enabled_text;
  std::set<std::string> cases;
  size_t at = 0;
  while (at < source.size()) {
    // A macro may break its line after the comma: `rest` is the rest of the
    // source.
    std::string_view rest =
        absl::StripLeadingAsciiWhitespace(source.substr(at));
    at = source.find('\n', at) + 1;  // the text ends with a line break
    if (!ConsumeTestMacro(&rest)) continue;
    std::string found = CaseAfterMacro(rest);
    if (!found.empty()) cases.insert(found);
  }
  return cases;
}

std::vector<Refusal> KnownBugTestsProblems(
    std::string_view table, std::string_view model_only,
    const std::set<std::string> &bugs,
    const std::map<std::string, GuestRule> &rules,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        source_text,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        row_text) {
  std::vector<Refusal> problems;
  std::set<std::string> seen;
  int line = 0;
  for (std::string_view raw : absl::StrSplit(table, '\n')) {
    ++line;
    std::string_view text = absl::StripAsciiWhitespace(raw);
    if (text.empty() || text.front() == '#') continue;
    std::optional<Row> row = ParseRow(line, text, &problems);
    if (!row.has_value()) {
      // The line names its bug whatever else is wrong with it.
      seen.insert(std::string(
          absl::StripAsciiWhitespace(text.substr(0, text.find('|')))));
      continue;
    }
    JudgeRow(*row, bugs, &seen, rules, source_text, row_text, &problems);
  }
  JudgeModelOnly(model_only, bugs, &seen, &problems);
  for (const std::string &bug : bugs) {
    if (seen.contains(bug)) continue;
    Refuse(
        &problems,
        Phrase("formal/known_bug_tests.txt has no row for the known bug ", bug,
               ", and formal/known_bug_model_only.txt has no line for it"),
        Phrase("add `", bug,
               " | //target Suite.Case` naming the test that fails if the "
               "code made that mistake, or `",
               bug, " | limitation: Fnnnn` naming the open row, or the line `",
               bug,
               " | WHY` to formal/known_bug_model_only.txt if it has no "
               "code counterpart, or (only for an old bug that has no test "
               "yet, and only with a `Grows:` trailer) `unmapped: ",
               bug, "`"));
  }
  return problems;
}

}  // namespace dcfs
