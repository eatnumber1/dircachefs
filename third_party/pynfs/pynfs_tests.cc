// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The runner's test-list parser, request precedence, results reader and
// baseline (pynfs_tests.h).
#include "third_party/pynfs/pynfs_tests.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/status.h"

namespace dcfs {

absl::StatusOr<std::vector<std::string>> ParsePynfsTestList(
    std::string_view text) {
  std::vector<std::string> codes;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.front() == '#') continue;
    codes.emplace_back(line);
  }
  if (codes.empty()) {
    return InvalidArgumentErrorBuilder() << "the list names no test codes";
  }
  return codes;
}

namespace {

// The words of a baseline line or of a failure's message, as
// ParsePynfsBaseline splits a line: runs of spaces, tabs and carriage returns
// separate them.
constexpr std::string_view kBlanks = " \t\r";

// Every suite and every class, for the parsers to try in turn.
constexpr PynfsSuite kSuites[] = {PynfsSuite::k40, PynfsSuite::k41};
constexpr PynfsClass kClasses[] = {PynfsClass::kPass, PynfsClass::kWarning,
                                   PynfsClass::kOmit, PynfsClass::kFailure,
                                   PynfsClass::kUnsupported};

}  // namespace

std::string_view PynfsSuiteId(PynfsSuite suite) {
  switch (suite) {
    case PynfsSuite::k40:
      return "40";
    case PynfsSuite::k41:
      return "41";
  }
  return "";
}

absl::StatusOr<PynfsSuite> ParsePynfsSuite(std::string_view id) {
  for (PynfsSuite suite : kSuites) {
    if (PynfsSuiteId(suite) == id) return suite;
  }
  return InvalidArgumentErrorBuilder()
         << "'" << id << "' is not a suite (40 or 41)";
}

std::string_view PynfsClassName(PynfsClass outcome) {
  switch (outcome) {
    case PynfsClass::kPass:
      return "PASS";
    case PynfsClass::kWarning:
      return "WARNING";
    case PynfsClass::kOmit:
      return "OMIT";
    case PynfsClass::kFailure:
      return "FAILURE";
    case PynfsClass::kUnsupported:
      return "UNSUPPORTED";
  }
  return "";
}

absl::StatusOr<PynfsClass> ParsePynfsClass(std::string_view word) {
  for (PynfsClass outcome : kClasses) {
    if (PynfsClassName(outcome) == word) return outcome;
  }
  return InvalidArgumentErrorBuilder()
         << "'" << word
         << "' is not an outcome class (PASS, WARNING, OMIT, FAILURE or "
            "UNSUPPORTED)";
}

absl::StatusOr<std::vector<PynfsResult>> ParsePynfsResults(
    std::string_view text) {
  std::vector<PynfsResult> results;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::MaxSplits('\t', 3));
    if (fields.size() != 4) {
      return InvalidArgumentErrorBuilder()
             << "a results line needs CODE, class, milliseconds and message: "
             << line;
    }
    ASSIGN_OR_RETURN(PynfsClass outcome, ParsePynfsClass(fields[1]),
                     _ << "in the results line " << line);
    int64_t ms = 0;
    if (!absl::SimpleAtoi(fields[2], &ms)) {
      return InvalidArgumentErrorBuilder()
             << "'" << fields[2]
             << "' is not a number of milliseconds: " << line;
    }
    results.push_back(
        {std::string(fields[0]), PynfsOutcome{outcome, absl::Milliseconds(ms),
                                              std::string(fields[3])}});
  }
  return results;
}

absl::StatusOr<std::vector<PynfsBaselineEntry>> ParsePynfsBaseline(
    std::string_view text) {
  std::vector<PynfsBaselineEntry> entries;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string> words =
        absl::StrSplit(line, absl::ByAnyChar(kBlanks), absl::SkipEmpty());
    std::string_view shown = absl::StripTrailingAsciiWhitespace(line);
    auto invalid = [shown](std::string_view what) -> absl::Status {
      return InvalidArgumentErrorBuilder()
             << "need <CODE> <40|41> <plain> <dcfs> <message> | <why>, " << what
             << ": " << shown;
    };
    if (words.size() < 5) return invalid("too few fields");
    auto bar = std::find(words.begin() + 4, words.end(), "|");
    if (bar == words.end()) return invalid("no bar");
    if (bar == words.begin() + 4) return invalid("no message");
    if (bar + 1 == words.end()) return invalid("no why");
    ASSIGN_OR_RETURN(PynfsSuite suite, ParsePynfsSuite(words[1]),
                     _ << "in the line " << shown);
    ASSIGN_OR_RETURN(PynfsClass plain, ParsePynfsClass(words[2]),
                     _ << "in the line " << shown);
    ASSIGN_OR_RETURN(PynfsClass dcfs, ParsePynfsClass(words[3]),
                     _ << "in the line " << shown);
    std::vector<std::string> why(bar + 1, words.end());
    std::optional<std::string> uncovered_row;
    if (why[0] == "UNCOVERED") {
      if (why.size() < 3 || why[1].size() < 2 || why[1].back() != ':') {
        return invalid("UNCOVERED needs <row>: and a why");
      }
      uncovered_row = why[1].substr(0, why[1].size() - 1);
      why.erase(why.begin(), why.begin() + 2);
    }
    entries.push_back({words[0], suite, plain, dcfs,
                       absl::StrJoin(words.begin() + 4, bar, " "),
                       absl::StrJoin(why, " "), uncovered_row});
  }
  return entries;
}

namespace {

// The message with each run of blanks read as one space, the form an entry's
// message is kept in (ParsePynfsBaseline joins its words with one space).
std::string CollapseBlanks(std::string_view text) {
  return absl::StrJoin(
      absl::StrSplit(text, absl::ByAnyChar(kBlanks), absl::SkipEmpty()), " ");
}

// A side with a PASS or WARNING class has no failure to compare.
bool CarriesMessage(const PynfsOutcome &o, const PynfsBaselineEntry &e) {
  return o.outcome == PynfsClass::kPass || o.outcome == PynfsClass::kWarning ||
         absl::StrContains(CollapseBlanks(o.msg), e.message);
}

}  // namespace

const PynfsBaselineEntry *absl_nullable FindPynfsBaseline(
    const std::vector<PynfsBaselineEntry> &baseline, PynfsSuite suite,
    std::string_view code, const PynfsOutcome &plain,
    const PynfsOutcome &dcfs) {
  for (const PynfsBaselineEntry &e : baseline) {
    if (e.suite == suite && e.code == code && e.plain == plain.outcome &&
        e.dcfs == dcfs.outcome && CarriesMessage(plain, e) &&
        CarriesMessage(dcfs, e)) {
      return &e;
    }
  }
  return nullptr;
}

std::optional<std::vector<std::string>> PynfsRequestOverride(
    const std::vector<std::string> &explicit_request,
    const std::vector<std::string> &cmdline_codes) {
  if (!explicit_request.empty()) return explicit_request;
  if (!cmdline_codes.empty()) return cmdline_codes;
  return std::nullopt;
}

bool IsPynfsServerHelperReboot(const std::vector<std::string> &args) {
  return args.size() == 2 && args[0] == kPynfsServerHelperArg &&
         args[1] == "reboot";
}

bool IsPynfsServerHelperWaitGraceEnd(const std::vector<std::string> &args) {
  return args.size() == 2 && args[0] == kPynfsServerHelperArg &&
         args[1] == "wait-grace-end";
}

}  // namespace dcfs
