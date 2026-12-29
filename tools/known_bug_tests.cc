// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/known_bug_tests.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/testonly/glob_match.h"
#include "groundrules/refusal.h"
#include "tools/guest_test_graph.h"

namespace dcfs {

namespace {

constexpr std::string_view kModelOnly = "model-only:";
constexpr std::string_view kLimitation = "limitation:";
constexpr std::string_view kPlanned = "planned:";
constexpr std::string_view kFormalPrefix = "//formal:known_bug_";
constexpr std::string_view kTestSuffix = "_test";

struct Test {
  std::string label;
  std::string test_case;  // `Suite.Case`, or empty
};

enum class Kind { kTests, kLimitation, kPlanned, kUnmapped };

struct Row {
  int line = 0;
  std::string bug = {};
  Kind kind = Kind::kTests;
  std::vector<Test> tests = {};
  std::string followup = {};  // a limitation's or a plan's `Fnnnn`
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
         absl::StartsWith(field, kLimitation) ||
         absl::StartsWith(field, kPlanned);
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

// The row of a `BUG | limitation: Fnnnn` or `BUG | planned: Fnnnn` line (or a
// refused `model-only:`), from the one field after the bug.
std::optional<Row> ParseReason(Row row, std::string_view field,
                               std::vector<Refusal> *problems) {
  if (absl::ConsumePrefix(&field, kModelOnly)) {
    RefuseModelOnlyHere(row, problems);
    return std::nullopt;
  }
  bool planned = absl::ConsumePrefix(&field, kPlanned);
  if (!planned) absl::ConsumePrefix(&field, kLimitation);
  row.kind = planned ? Kind::kPlanned : Kind::kLimitation;
  std::string_view word = planned ? kPlanned : kLimitation;
  row.followup = std::string(absl::StripAsciiWhitespace(field));
  if (!IsFollowupId(row.followup)) {
    Refuse(problems,
           At(row.line, Phrase("says `", word, " ", row.followup,
                               "`, which names no row")),
           Phrase("write `", word, " Fnnnn`"));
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
           Phrase("write `", row.bug, " | //target Suite.Case`, `", row.bug,
                  " | limitation: Fnnnn` or `", row.bug,
                  " | planned: Fnnnn`, or the line `", row.bug,
                  " | WHY` in formal/known_bug_model_only.txt or, for an old "
                  "bug, `unmapped: ",
                  row.bug, "`"));
    return std::nullopt;
  }
  if (fields.size() > 1 && absl::c_any_of(fields, IsReason)) {
    Refuse(problems,
           At(line, Phrase("mixes a `model-only:`, `limitation:` or "
                           "`planned:` with other fields")),
           Phrase("a row is tests, or one of these"));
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

}  // namespace

GtestSource TestSource(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        source_text) {
  std::vector<std::string> sources = rules.at(label).srcs;
  for (const std::string &binary : GuestBinaries(label, rules)) {
    sources.insert(sources.end(), rules.at(binary).srcs.begin(),
                   rules.at(binary).srcs.end());
  }
  GtestSource all;
  for (const std::string &src : sources) {
    if (!absl::EndsWith(src, ".cc")) continue;
    std::optional<std::string> text = source_text(src);
    if (!text.has_value()) continue;
    GtestSource one = ScanGtest(*text);
    all.cases.merge(one.cases);
    all.param_cases.merge(one.param_cases);
    for (auto &[suite, prefixes] : one.prefixes) {
      all.prefixes[suite].merge(prefixes);
    }
  }
  return all;
}

absl::btree_set<std::string> TestCases(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        source_text) {
  return TestSource(label, rules, source_text).cases;
}

namespace {

// Whether `name` matches one of the `:`-separated glob patterns.
bool AnyGlobMatches(std::string_view patterns, std::string_view name) {
  std::vector<std::string_view> parts = absl::StrSplit(patterns, ':');
  return absl::c_any_of(parts, [name](std::string_view pattern) {
    return GlobMatches(pattern, name);
  });
}

// The last --gtest_filter among the words of `args` (gtest takes the last
// flag), if there is one.
std::optional<std::string> LastFilterOf(std::string_view args) {
  constexpr std::string_view kFlag = "--gtest_filter=";
  std::optional<std::string> filter;
  for (std::string_view word : absl::StrSplit(args, ' ', absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&word, kFlag)) filter = std::string(word);
  }
  return filter;
}

// The arguments the guest of a unit test passes its binary: the text of the
// file /test/args that the rule of its initramfs puts in the image (bedrock's
// @bedrock//test/qemu:unit_initramfs.bzl), or an error if it puts none there.
absl::StatusOr<std::string> InitramfsArgsOf(const GuestRule &initramfs) {
  for (std::string_view word : initramfs.args) {
    if (absl::ConsumePrefix(&word, "test/args=")) return std::string(word);
  }
  return absl::InvalidArgumentError(absl::StrCat(
      "the arguments of ", initramfs.name, " have no `test/args=` text"));
}

}  // namespace

absl::StatusOr<std::string> GtestArgsOf(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules) {
  const GuestRule &test = rules.at(label);
  if (test.kind == "cc_test" && !IsUmlGuestTest(test)) {
    return absl::StrJoin(test.args, " ");
  }
  // A test the macros make passes its args to the guest in the command of its
  // initramfs, which a UML target shares with its base.
  const GuestRule *initramfs = GuestInitramfsOf(label, rules);
  std::string_view stem = label;
  if (initramfs == nullptr && absl::ConsumeSuffix(&stem, "_uml")) {
    auto base = rules.find(absl::StrCat(stem, "_initramfs"));
    if (base != rules.end()) initramfs = &base->second;
  }
  if (initramfs == nullptr) {
    return absl::NotFoundError(
        absl::StrCat("no initramfs rule of ", label, " in the graph"));
  }
  return InitramfsArgsOf(*initramfs);
}

absl::StatusOr<std::optional<std::string>> GtestFilterOf(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules) {
  absl::StatusOr<std::string> args = GtestArgsOf(label, rules);
  if (!args.ok()) return args.status();
  return LastFilterOf(*args);
}

bool GtestFilterRuns(std::string_view filter, std::string_view name) {
  // gtest: patterns are `:`-separated; the first `-` ends the positive ones
  // (an empty positive part is `*` only when there is a negative part, and
  // with none an empty filter runs nothing).
  std::vector<std::string_view> parts = absl::StrSplit(filter, '-');
  std::string positive(
      parts.front().empty() && parts.size() > 1 ? "*" : parts.front());
  if (!AnyGlobMatches(positive, name)) return false;
  if (parts.size() == 1) return true;
  parts.erase(parts.begin());
  return !AnyGlobMatches(absl::StrJoin(parts, "-"), name);
}

namespace {

// Whether gtest skips the case as disabled (kDisableTestFilter, applied to
// the suite and the test name).
bool IsDisabledCase(std::string_view test_case) {
  std::vector<std::string_view> names = absl::StrSplit(test_case, '.');
  return absl::c_any_of(names, [](std::string_view name) {
    return absl::StartsWith(name, "DISABLED_");
  });
}

// The names gtest gives the case: itself, or for a TEST_P case an instance
// `Prefix/Suite.Case/0` for each prefix of its suite (the filters that tell
// instances apart are refused first: FilterNamesInstances). Empty if a TEST_P
// case has no instantiation in the sources.
std::vector<std::string> InstanceNames(const GtestSource &source,
                                       const std::string &test_case) {
  if (!source.param_cases.contains(test_case)) return {test_case};
  std::vector<std::string> names;
  auto prefixes =
      source.prefixes.find(test_case.substr(0, test_case.find('.')));
  if (prefixes == source.prefixes.end()) return names;
  for (const std::string &prefix : prefixes->second) {
    names.push_back(absl::StrCat(prefix, "/", test_case, "/0"));
  }
  return names;
}

// Whether a pattern of the filter picks an instance of the case: its last
// `/` part has a digit or `?` (not just `*`) and what is before it matches the
// case under one of its prefixes. How many instances a suite has is not in
// the sources, so such a filter cannot be judged.
bool FilterNamesInstances(std::string_view filter, const GtestSource &source,
                          const std::string &test_case) {
  if (!source.param_cases.contains(test_case)) return false;
  auto prefixes =
      source.prefixes.find(test_case.substr(0, test_case.find('.')));
  if (prefixes == source.prefixes.end()) return false;
  std::vector<std::string_view> patterns =
      absl::StrSplit(filter, absl::ByAnyChar(":-"));
  return absl::c_any_of(patterns, [&](std::string_view pattern) {
    size_t slash = pattern.rfind('/');
    if (slash == std::string_view::npos) return false;
    std::string_view index = pattern.substr(slash + 1);
    if (index.find_first_of("0123456789?") == std::string_view::npos) {
      return false;
    }
    return absl::c_any_of(prefixes->second, [&](const std::string &prefix) {
      return GlobMatches(pattern.substr(0, slash),
                         absl::StrCat(prefix, "/", test_case));
    });
  });
}

// The case is the target's, but its --gtest_filter may leave it out, and
// gtest skips a disabled one: it would then never run there, and the row
// would prove nothing.
void JudgeFilter(const Row &row, const Test &test, const GtestSource &source,
                 const absl::btree_map<std::string, GuestRule> &rules,
                 std::vector<Refusal> *problems) {
  absl::StatusOr<std::string> args = GtestArgsOf(test.label, rules);
  if (!args.ok()) {
    Refuse(problems,
           At(row.line,
              Phrase("names the case ", test.test_case, " of ", test.label,
                     ", whose --gtest_filter cannot be read: ",
                     args.status().ToString(
                         absl::StatusToStringMode::kWithNoExtraData))),
           Phrase("name a test whose filter the check reads (the args of a "
                  "cc_test, or the guest args in its initramfs command), or "
                  "teach tools/known_bug_tests.cc this shape"));
    return;
  }
  std::vector<std::string_view> words = absl::StrSplit(*args, ' ');
  if (IsDisabledCase(test.test_case) &&
      !absl::c_linear_search(words, "--gtest_also_run_disabled_tests")) {
    Refuse(problems,
           At(row.line,
              Phrase("names the case ", test.test_case, " of ", test.label,
                     ", which gtest skips as disabled (a suite or "
                     "case named DISABLED_...)")),
           Phrase("rename the case without DISABLED_, or name a target that "
                  "passes --gtest_also_run_disabled_tests"));
    return;
  }
  std::optional<std::string> filter = LastFilterOf(*args);
  if (!filter.has_value()) return;
  if (FilterNamesInstances(*filter, source, test.test_case)) {
    Refuse(problems,
           At(row.line, Phrase("names the case ", test.test_case, " of ",
                               test.label, ", whose --gtest_filter=", *filter,
                               " names instances of it, and the check does "
                               "not know how many a suite has")),
           Phrase("name a target whose filter does not name instances (a * "
                  "in their place runs them all)"));
    return;
  }
  std::vector<std::string> names = InstanceNames(source, test.test_case);
  if (names.empty()) {
    Refuse(problems,
           At(row.line,
              Phrase("names the case ", test.test_case, " of ", test.label,
                     ", a parameterized case whose suite has no "
                     "INSTANTIATE_TEST_SUITE_P in its sources")),
           Phrase("name a case whose suite is instantiated there, so the "
                  "check can judge the instances against the filter"));
    return;
  }
  if (absl::c_any_of(names, [&filter](const std::string &name) {
        return GtestFilterRuns(*filter, name);
      })) {
    return;
  }
  Refuse(problems,
         At(row.line, Phrase("names the case ", test.test_case, " of ",
                             test.label, ", which the test's --gtest_filter=",
                             *filter, " excludes, so it never runs there")),
         Phrase("name the target whose filter runs the case (its siblings in "
                "BUILD.bazel run the others), or change the filter"));
}

// Whether the test is positively a shell guest: a test of a guest script, not
// a gtest binary. A UML guest of an --e2e script, a trace test of a guest
// script (not `unit`), a qemu_test that is not a --unit guest, and a host
// shell test.
bool IsShellGuest(const std::string &label,
                  const absl::btree_map<std::string, GuestRule> &rules) {
  const GuestRule &test = rules.at(label);
  if (test.kind == "_tla_trace_test") return !test.unit;
  if (IsUmlGuestTest(test)) return !E2eScript(test).empty();
  // A host shell test has no gtest cases by its kind; a qemu_test guest is a
  // shell guest unless it runs a unit binary.
  // A test that runs a binary is no shell test, whatever its kind.
  if (!GuestBinaries(label, rules).empty()) return false;
  if (test.kind == "sh_test") return true;
  if (test.kind != "_host_sh_test") return false;
  return !IsGuestTest(test) || !absl::c_linear_search(test.args, "--unit");
}

// Whether the test is a proof of the code (bedrock's _verdict_test, named
// NAME_proof_test), not one of the runs beside it that show what it finds.
bool IsProof(const std::string &label, const GuestRule &test) {
  return test.kind == "_verdict_test" && absl::EndsWith(label, "_proof_test");
}

void JudgeTest(
    const Row &row, const Test &test,
    const absl::btree_map<std::string, GuestRule> &rules,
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
  GtestSource source = TestSource(test.label, rules, source_text);
  const absl::btree_set<std::string> &cases = source.cases;
  // A bare target is accepted only when it is positively a shell guest or a
  // proof.
  bool alone =
      IsShellGuest(test.label, rules) || IsProof(test.label, found->second);
  if (cases.empty() && !(alone && test.test_case.empty())) {
    if (alone) {
      Refuse(problems,
             At(row.line,
                Phrase("names the case ", test.test_case, " of ", test.label,
                       ", which is not a TEST, TEST_F or TEST_P of "
                       "its sources")),
             Phrase("spell the case as Suite.Case, as the source defines it, "
                    "or name the target alone if it is a guest test or a "
                    "proof"));
      return;
    }
    Refuse(problems,
           At(row.line, Phrase("names ", test.label,
                               ", whose sources yield no gtest cases and "
                               "which is neither a shell guest test nor a "
                               "proof")),
           Phrase("name a test target that defines TEST, TEST_F or TEST_P "
                  "cases, or a guest shell test or a proof (NAME_proof_test) "
                  "alone; a test whose binary "
                  "the graph cannot find is refused"));
    return;
  }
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
  if (cases.contains(test.test_case)) {
    JudgeFilter(row, test, source, rules, problems);
    return;
  }
  Refuse(
      problems,
      At(row.line, Phrase("names the case ", test.test_case, " of ", test.label,
                          ", which is not a TEST, TEST_F or TEST_P of its "
                          "sources")),
      Phrase("spell the case as Suite.Case, as the source defines it"));
}

// The follow-up row that a limitation or a planned bug names: it must be open,
// so that it isn't closed while the bug has no test.
void JudgeFollowup(
    const Row &row,
    absl::FunctionRef<std::optional<std::string>(const std::string &)> row_text,
    std::vector<Refusal> *absl_nonnull problems) {
  bool planned = row.kind == Kind::kPlanned;
  std::string_view as =
      planned ? "as the one that brings the code" : "as a limitation";
  std::string_view open =
      planned ? "that brings the code" : "that records the limitation";
  std::optional<std::string> text = row_text(row.followup);
  if (!text.has_value()) {
    Refuse(problems,
           At(row.line, Phrase("names the row ", row.followup, " ", as,
                               ", but it has no file "
                               "docs/plan/followups/",
                               row.followup, ".tsv")),
           Phrase("name the open row ", open, " (ls docs/plan/followups/)"));
    return;
  }
  FollowupState state = FollowupStateOf(*text);
  if (state.row == FollowupRow::kOpen) return;
  if (state.row == FollowupRow::kNoState) {
    Refuse(problems,
           At(row.line, Phrase("names the row ", row.followup, " ", as,
                               ", but its file states no "
                               "state")),
           Phrase("give the row's file its state in the fifth field (open "
                  "or closed), or name another row"));
    return;
  }
  if (state.row == FollowupRow::kUnknown) {
    Refuse(problems,
           At(row.line, Phrase("names the row ", row.followup, " ", as,
                               ", but its state `", state.status,
                               "` is not one the check knows "
                               "(tools/known_bug_tests.cc lists them)")),
           Phrase("give the row one of the listed states, or add the new "
                  "one to FollowupStateOf with whether it is open"));
    return;
  }
  if (planned) {
    Refuse(problems,
           At(row.line, Phrase("names the row ", row.followup, " ", as,
                               ", but it is closed")),
           Phrase("map the bug to the test that fails if the code makes the "
                  "mistake, or name the open row that brings the code now"));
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

// Whether `rest` starts with TEST(, TEST_F( or TEST_P(, which it consumes;
// `param` says it was TEST_P.
bool ConsumeTestMacro(std::string_view *rest, bool *param) {
  if (!absl::ConsumePrefix(rest, "TEST")) return false;
  *param = absl::ConsumePrefix(rest, "_P");
  if (!*param) absl::ConsumePrefix(rest, "_F");
  return absl::ConsumePrefix(rest, "(");
}

// Whether `rest` starts with INSTANTIATE_TEST_SUITE_P( or the older
// INSTANTIATE_TEST_CASE_P(, which it consumes.
bool ConsumeInstantiate(std::string_view *rest) {
  return absl::ConsumePrefix(rest, "INSTANTIATE_TEST_SUITE_P(") ||
         absl::ConsumePrefix(rest, "INSTANTIATE_TEST_CASE_P(");
}

// The prefix and the suite of an INSTANTIATE_TEST_SUITE_P, from the text after
// its `(`; both empty if it is not of the form `Prefix, Suite`.
std::pair<std::string, std::string> InstantiationOf(std::string_view rest) {
  std::string prefix(ConsumeWord(&rest));
  rest = absl::StripLeadingAsciiWhitespace(rest);
  if (prefix.empty() || !absl::ConsumePrefix(&rest, ",")) return {};
  return {prefix, std::string(ConsumeWord(&rest))};
}

// The lines of formal/known_bug_model_only.txt (`BUG | WHY`) judged as rows:
// the bug is a known bug, has no row in the other file, and gives a reason.
void JudgeModelOnly(std::string_view text,
                    const absl::btree_set<std::string> &bugs,
                    absl::btree_set<std::string> *seen,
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
    const Row &row, const absl::btree_set<std::string> &bugs,
    absl::btree_set<std::string> *seen,
    const absl::btree_map<std::string, GuestRule> &rules,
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
  } else if (row.kind == Kind::kLimitation || row.kind == Kind::kPlanned) {
    JudgeFollowup(row, row_text, problems);
  } else {
    for (const Test &test : row.tests) {
      JudgeTest(row, test, rules, source_text, problems);
    }
  }
}

}  // namespace

FollowupState FollowupStateOf(std::string_view row_text) {
  constexpr size_t kStateField = 4;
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

absl::btree_set<std::string> DeclaredKnownBugs(
    const absl::btree_map<std::string, GuestRule> &rules) {
  absl::btree_set<std::string> declared;
  for (const auto &[label, rule] : rules) {
    if (!IsFormalKnownBug(label, rule)) continue;
    std::string name = KnownBugName(label);
    declared.insert(name.empty() ? label : name);
  }
  return declared;
}

std::vector<Refusal> UnlistedKnownBugProblems(
    const absl::btree_set<std::string> &declared,
    const absl::btree_set<std::string> &listed) {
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

GtestSource ScanGtest(std::string_view source) {
  std::string enabled_text = EnabledText(source);
  source = enabled_text;
  GtestSource scan;
  size_t at = 0;
  while (at < source.size()) {
    // A macro may break its line after the comma: `rest` is the rest of the
    // source.
    std::string_view rest =
        absl::StripLeadingAsciiWhitespace(source.substr(at));
    at = source.find('\n', at) + 1;  // the text ends with a line break
    bool param = false;
    if (ConsumeInstantiate(&rest)) {
      auto [prefix, suite] = InstantiationOf(rest);
      if (!suite.empty()) scan.prefixes[suite].insert(prefix);
    } else if (ConsumeTestMacro(&rest, &param)) {
      std::string found = CaseAfterMacro(rest);
      if (found.empty()) continue;
      scan.cases.insert(found);
      if (param) scan.param_cases.insert(found);
    }
  }
  return scan;
}

absl::btree_set<std::string> GtestCases(std::string_view source) {
  return ScanGtest(source).cases;
}

std::vector<Refusal> KnownBugTestsProblems(
    std::string_view table, std::string_view model_only,
    const absl::btree_set<std::string> &bugs,
    const absl::btree_map<std::string, GuestRule> &rules,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        source_text,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        row_text) {
  std::vector<Refusal> problems;
  absl::btree_set<std::string> seen;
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
               bug, " | limitation: Fnnnn` naming the open row, or `", bug,
               " | planned: Fnnnn` naming the open row that brings its code, "
               "or the line `",
               bug,
               " | WHY` to formal/known_bug_model_only.txt if it has no "
               "code counterpart, or (only for an old bug that has no test "
               "yet, and only with a `Grows:` trailer) `unmapped: ",
               bug, "`"));
  }
  return problems;
}

}  // namespace dcfs
