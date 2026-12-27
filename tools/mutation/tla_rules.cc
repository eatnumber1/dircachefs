// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/tla_rules.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// Reads the marks of a source, a line at a time.
class AridMarks {
 public:
  absl::Status Read(int number, std::string_view line) {
    static const absl::NoDestructor<RE2> kMark(
        R"((.*?)\\\* mutation: arid(?: (begin|end))?(.*))", RE2::Latin1);
    std::string_view before;
    std::string_view kind;
    std::string_view reason;
    if (!RE2::FullMatch(line, *kMark, &before, &kind, &reason)) {
      return absl::OkStatus();
    }
    bool has_reason = !absl::StripAsciiWhitespace(reason).empty();
    if (kind == "end") return End(number);
    if (kind == "begin") return Begin(number, has_reason);
    if (!has_reason || absl::StripAsciiWhitespace(before).empty()) {
      return InvalidArgumentErrorBuilder()
             << "line " << number
             << ": `\\* mutation: arid REASON` ends a line of code and needs a "
                "reason";
    }
    lines_.insert(number);
    return absl::OkStatus();
  }

  absl::StatusOr<absl::btree_set<int>> Finish() && {
    if (begin_.has_value()) {
      return InvalidArgumentErrorBuilder()
             << "line " << *begin_ << ": `arid begin` is never closed";
    }
    return std::move(lines_);
  }

 private:
  absl::Status Begin(int number, bool has_reason) {
    if (!has_reason) {
      return InvalidArgumentErrorBuilder()
             << "line " << number << ": `arid begin` needs a reason";
    }
    if (begin_.has_value()) {
      return InvalidArgumentErrorBuilder()
             << "line " << number << ": nested `arid begin`";
    }
    begin_ = number;
    return absl::OkStatus();
  }

  absl::Status End(int number) {
    if (!begin_.has_value()) {
      return InvalidArgumentErrorBuilder()
             << "line " << number << ": `arid end` without `arid begin`";
    }
    for (int line = *begin_; line <= number; ++line) lines_.insert(line);
    begin_.reset();
    return absl::OkStatus();
  }

  absl::btree_set<int> lines_;
  std::optional<int> begin_;
};

}  // namespace

absl::StatusOr<absl::btree_set<int>> AridTlaLines(std::string_view source) {
  AridMarks marks;
  int number = 0;
  for (std::string_view line : absl::StrSplit(source, '\n')) {
    RETURN_IF_ERROR(marks.Read(++number, line));
  }
  return std::move(marks).Finish();
}

absl::StatusOr<TlaAridRules> TlaAridRules::Parse(std::string_view text) {
  static const absl::NoDestructor<RE2> kRule(
      R"(def-regex\s+(\S+)\s+\| .*\S.*)");
  TlaAridRules rules;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.starts_with('#')) continue;
    std::string regex;
    if (!RE2::FullMatch(line, *kRule, &regex)) {
      return InvalidArgumentErrorBuilder()
             << "tla_arid.txt:" << number
             << ": want `def-regex REGEX | reason`: " << line;
    }
    auto compiled = std::make_unique<RE2>(regex, RE2::Quiet);
    if (!compiled->ok()) {
      return InvalidArgumentErrorBuilder()
             << "tla_arid.txt:" << number << ": " << compiled->error();
    }
    rules.definitions_.push_back(std::move(compiled));
  }
  return rules;
}

bool TlaAridRules::IsArid(std::string_view definition) const {
  return absl::c_any_of(definitions_, [&](const auto &regex) {
    return RE2::PartialMatch(definition, *regex);
  });
}

absl::StatusOr<std::vector<std::vector<std::string>>> ParseTlaSets(
    std::string_view text) {
  std::vector<std::vector<std::string>> sets;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    std::pair<std::string_view, std::string_view> code =
        absl::StrSplit(line, absl::MaxSplits('#', 1));
    if (absl::StripAsciiWhitespace(code.first).empty()) continue;
    std::pair<std::string_view, std::string_view> parts =
        absl::StrSplit(code.first, absl::MaxSplits(':', 1));
    std::vector<std::string> members = absl::StrSplit(
        parts.second, absl::ByAnyChar(" \t\r"), absl::SkipEmpty());
    if (absl::StripAsciiWhitespace(parts.first).empty() || members.size() < 2) {
      return InvalidArgumentErrorBuilder()
             << "tla_sets.txt:" << number
             << ": want `name: a b ...` with two or more members: " << line;
    }
    sets.push_back(std::move(members));
  }
  return sets;
}

}  // namespace dcfs
