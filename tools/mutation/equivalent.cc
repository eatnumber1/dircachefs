// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/equivalent.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "simdjson.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/one_line.h"

namespace dcfs {
namespace {

// Of the text that a message quotes. chosen: with the file and the function it
// fits a line of a log.
constexpr int kQuoted = 40;

absl::StatusOr<std::string> Field(simdjson::dom::element entry,
                                  std::string_view name, bool may_be_empty) {
  std::string_view value;
  if (entry.at_key(name).get(value) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "needs a string `" << name << "`";
  }
  if (!may_be_empty && absl::StripAsciiWhitespace(value).empty()) {
    return InvalidArgumentErrorBuilder() << "has an empty `" << name << "`";
  }
  return std::string(value);
}

absl::StatusOr<EquivalentMutant> ParseEntry(std::string_view line) {
  simdjson::dom::parser parser;
  simdjson::dom::element object;
  if (parser.parse(line.data(), line.size()).get(object) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "is not JSON";
  }
  EquivalentMutant entry;
  ASSIGN_OR_RETURN(entry.file, Field(object, "file", false));
  ASSIGN_OR_RETURN(entry.function, Field(object, "function", false));
  ASSIGN_OR_RETURN(entry.op, Field(object, "op", false));
  ASSIGN_OR_RETURN(entry.before, Field(object, "before", false));
  ASSIGN_OR_RETURN(entry.after, Field(object, "after", true));
  ASSIGN_OR_RETURN(entry.reason, Field(object, "reason", false));
  int64_t nth = 0;
  if (object.at_key("nth").get(nth) == simdjson::SUCCESS) {
    entry.nth = static_cast<int>(nth);
  }
  return entry;
}

}  // namespace

absl::StatusOr<std::vector<EquivalentMutant>> ParseEquivalents(
    std::string_view text) {
  std::vector<EquivalentMutant> entries;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    std::string_view stripped = absl::StripAsciiWhitespace(line);
    if (stripped.empty() || stripped.front() == '#') continue;
    absl::StatusOr<EquivalentMutant> entry = ParseEntry(stripped);
    if (!entry.ok()) {
      return absl::StatusBuilder(entry.status()).SetPrepend()
             << "equivalent.txt:" << number << ": the entry ";
    }
    entries.push_back(*std::move(entry));
  }
  return entries;
}

bool Matches(const EquivalentMutant &entry, const Mutant &mutant) {
  return entry.file == mutant.file && entry.function == mutant.function &&
         entry.op == mutant.op &&
         entry.nth.value_or(mutant.nth) == mutant.nth &&
         OneSpaced(entry.before) == OneSpaced(mutant.before) &&
         OneSpaced(entry.after) == OneSpaced(mutant.replacement);
}

std::vector<std::string> EquivalentWarnings(
    std::span<const EquivalentMutant> entries,
    std::span<const PlannedMutant> found) {
  std::vector<std::string> warnings;
  for (const EquivalentMutant &entry : entries) {
    auto count = absl::c_count_if(found, [&](const PlannedMutant &planned) {
      return Matches(entry, planned.mutant);
    });
    if (count == 1) continue;
    std::string where =
        absl::StrCat("equivalent.txt: ", entry.file, " ", entry.function, " ",
                     entry.op, " `", OneLine(entry.before, kQuoted), "` ");
    warnings.push_back(
        count == 0
            ? absl::StrCat(where, "matches no mutant: delete it or re-key it")
            : absl::StrCat(where, "matches ", count, " mutants: add `nth`"));
  }
  return warnings;
}

SplitMutants SplitEquivalents(std::span<const PlannedMutant> mutants,
                              std::span<const EquivalentMutant> entries) {
  SplitMutants split;
  for (const PlannedMutant &planned : mutants) {
    auto entry = absl::c_find_if(entries, [&](const EquivalentMutant &each) {
      return Matches(each, planned.mutant);
    });
    if (entry == entries.end()) {
      split.live.push_back(planned);
    } else {
      split.suppressed.push_back(planned);
      split.suppressed.back().reason = entry->reason;
    }
  }
  return split;
}

}  // namespace dcfs
