// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/mutant_record.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/status.h"
#include "simdjson.h"
#include "tools/mutation/json_text.h"
#include "tools/mutation/mutant.h"

namespace dcfs {
namespace {

constexpr std::array kLanguages = {
    std::pair(MutantLanguage::kCpp, std::string_view("cpp")),
    std::pair(MutantLanguage::kTla, std::string_view("tla")),
};
constexpr std::array kStatuses = {
    std::pair(MutantStatus::kKilled, std::string_view("killed")),
    std::pair(MutantStatus::kSurvived, std::string_view("survived")),
    std::pair(MutantStatus::kInvalid, std::string_view("invalid")),
    std::pair(MutantStatus::kSuppressed, std::string_view("suppressed")),
    std::pair(MutantStatus::kError, std::string_view("error")),
    std::pair(MutantStatus::kFlaky, std::string_view("flaky")),
    std::pair(MutantStatus::kUnconfirmed, std::string_view("unconfirmed")),
};
constexpr std::array kTestKinds = {
    std::pair(TestKind::kInside, std::string_view("inside")),
    std::pair(TestKind::kOutside, std::string_view("outside")),
    std::pair(TestKind::kUnknown, std::string_view("unknown")),
};

template <typename Names, typename Value>
std::string_view NameIn(const Names &names, Value value) {
  return absl::c_find_if(
             names, [&](const auto &entry) { return entry.first == value; })
      ->second;
}

template <typename Names>
auto ValueIn(const Names &names, std::string_view name) {
  auto found = absl::c_find_if(
      names, [&](const auto &entry) { return entry.second == name; });
  return found == names.end() ? std::nullopt : std::optional(found->first);
}

using JsonValue = simdjson::dom::element;

// The member `name`, or none if it is absent, null or of another type.
template <typename Value>
std::optional<Value> Member(JsonValue object, std::string_view name) {
  Value value;
  if (object.at_key(name).get(value) != simdjson::SUCCESS) return std::nullopt;
  return value;
}

std::string TextMember(JsonValue object, std::string_view name) {
  return std::string(Member<std::string_view>(object, name).value_or(""));
}

int NumberMember(JsonValue object, std::string_view name, int absent = 0) {
  return static_cast<int>(Member<int64_t>(object, name).value_or(absent));
}

void AddMutant(const PlannedMutant &planned, JsonObject &out) {
  const Mutant &mutant = planned.mutant;
  out.AddText("file", mutant.file);
  out.AddText("function", mutant.function);
  out.AddNumber("line", mutant.line);
  out.AddText("operator", mutant.operator_name);
  out.AddText("op", mutant.op);
  out.AddNumber("start", static_cast<int64_t>(mutant.start));
  out.AddNumber("end", static_cast<int64_t>(mutant.end));
  out.AddText("replacement", mutant.replacement);
  out.AddText("before", mutant.before);
  out.AddText("key", mutant.key);
  out.AddNumber("nth", mutant.nth);
  out.AddNumber("id", planned.id);
  if (planned.language == MutantLanguage::kTla) {
    out.AddText("lang", LanguageName(planned.language));
  }
  if (!planned.target.empty()) out.AddText("target", planned.target);
  if (!planned.reason.empty()) out.AddText("reason", planned.reason);
}

absl::StatusOr<PlannedMutant> MutantFrom(JsonValue object) {
  for (std::string_view name :
       {"file", "function", "op", "replacement", "before", "key"}) {
    if (!Member<std::string_view>(object, name).has_value()) {
      return InvalidArgumentErrorBuilder()
             << "a mutant has no `" << name << "`";
    }
  }
  std::string language = TextMember(object, "lang");
  if (!language.empty() && !LanguageNamed(language).has_value()) {
    return InvalidArgumentErrorBuilder() << "no such language: " << language;
  }
  // A result of an older run has only what the operator did.
  std::string operator_name = TextMember(object, "operator");
  if (operator_name.empty()) operator_name = TextMember(object, "op");
  return PlannedMutant{
      .mutant = {.file = TextMember(object, "file"),
                 .function = TextMember(object, "function"),
                 .line = NumberMember(object, "line"),
                 .operator_name = std::move(operator_name),
                 .op = TextMember(object, "op"),
                 .start = static_cast<size_t>(NumberMember(object, "start")),
                 .end = static_cast<size_t>(NumberMember(object, "end")),
                 .replacement = TextMember(object, "replacement"),
                 .before = TextMember(object, "before"),
                 .key = TextMember(object, "key"),
                 .nth = NumberMember(object, "nth", 1)},
      .id = NumberMember(object, "id"),
      .language = LanguageNamed(language).value_or(MutantLanguage::kCpp),
      .target = TextMember(object, "target"),
      .reason = TextMember(object, "reason")};
}

std::string TestsRunJson(const TestsRun &run) {
  JsonObject not_run;
  not_run.AddNumber("medium", run.medium);
  not_run.AddNumber("large", run.large);
  not_run.AddNumber("enormous", run.enormous);
  JsonObject out;
  out.AddNumber("inside", run.inside);
  out.AddNumber("outside", run.outside);
  out.AddNumber("outside_small", run.outside_small);
  out.AddJson("not_run", not_run.ToString());
  return out.ToString();
}

std::string ResultJson(const MutantResult &result) {
  JsonObject out;
  AddMutant(result.planned, out);
  out.AddText("status", StatusName(result.status));
  out.AddJson("seconds", absl::StrFormat("%.1f", result.seconds));
  out.AddText("killer", result.killer);
  if (result.killer_kind.has_value()) {
    out.AddText("killer_kind", NameIn(kTestKinds, *result.killer_kind));
  }
  if (result.killers.has_value()) {
    out.AddJson("killers", JsonStringArray(*result.killers));
  }
  if (result.outside_ran) out.AddFlag("outside_ran", true);
  if (result.outside_unknown) out.AddFlag("outside_unknown", true);
  if (result.outside_confirmed_in.has_value()) {
    out.AddNumber("outside_confirmed_in", *result.outside_confirmed_in);
  }
  if (result.tests_run.has_value()) {
    out.AddJson("tests_run", TestsRunJson(*result.tests_run));
  }
  if (!result.tail.empty()) out.AddText("tail", result.tail);
  if (!result.detail.empty()) out.AddText("detail", result.detail);
  return out.ToString();
}

std::optional<TestsRun> TestsRunFrom(JsonValue result) {
  std::optional<JsonValue> run = Member<JsonValue>(result, "tests_run");
  if (!run.has_value()) return std::nullopt;
  std::optional<JsonValue> not_run = Member<JsonValue>(*run, "not_run");
  if (!not_run.has_value()) return std::nullopt;
  return TestsRun{.inside = NumberMember(*run, "inside"),
                  .outside = NumberMember(*run, "outside"),
                  .outside_small = NumberMember(*run, "outside_small"),
                  .medium = NumberMember(*not_run, "medium"),
                  .large = NumberMember(*not_run, "large"),
                  .enormous = NumberMember(*not_run, "enormous")};
}

std::optional<std::vector<std::string>> KillersFrom(JsonValue result) {
  auto listed = Member<simdjson::dom::array>(result, "killers");
  if (!listed.has_value()) return std::nullopt;
  std::vector<std::string> killers;
  for (JsonValue killer : *listed) {
    std::string_view label;
    if (killer.get(label) == simdjson::SUCCESS) killers.emplace_back(label);
  }
  return killers;
}

absl::StatusOr<MutantResult> ResultFrom(JsonValue object) {
  ASSIGN_OR_RETURN(PlannedMutant planned, MutantFrom(object));
  std::string status_name = TextMember(object, "status");
  std::optional<MutantStatus> status = ValueIn(kStatuses, status_name);
  if (!status.has_value()) {
    return InvalidArgumentErrorBuilder()
           << "no such status of a mutant: `" << status_name << "`";
  }
  std::optional<int> confirmed;
  if (Member<int64_t>(object, "outside_confirmed_in").has_value()) {
    confirmed = NumberMember(object, "outside_confirmed_in");
  }
  return MutantResult{
      .planned = std::move(planned),
      .status = *status,
      .seconds = Member<double>(object, "seconds").value_or(0),
      .killer = TextMember(object, "killer"),
      .killer_kind = ValueIn(kTestKinds, TextMember(object, "killer_kind")),
      .killers = KillersFrom(object),
      .outside_ran = Member<bool>(object, "outside_ran").value_or(false),
      .outside_unknown =
          Member<bool>(object, "outside_unknown").value_or(false),
      .outside_confirmed_in = confirmed,
      .tests_run = TestsRunFrom(object),
      .tail = TextMember(object, "tail"),
      .detail = TextMember(object, "detail")};
}

template <typename Record>
absl::StatusOr<std::vector<Record>> ParseRecords(
    std::string_view json,
    absl::FunctionRef<absl::StatusOr<Record>(JsonValue)> parse) {
  simdjson::dom::parser parser;
  simdjson::dom::array records;
  if (parser.parse(json.data(), json.size()).get(records) !=
      simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "not a JSON array of mutants";
  }
  std::vector<Record> out;
  for (JsonValue record : records) {
    ASSIGN_OR_RETURN(out.emplace_back(), parse(record));
  }
  return out;
}

}  // namespace

std::string_view LanguageName(MutantLanguage language) {
  return NameIn(kLanguages, language);
}

std::optional<MutantLanguage> LanguageNamed(std::string_view name) {
  return ValueIn(kLanguages, name);
}

std::string_view StatusName(MutantStatus status) {
  return NameIn(kStatuses, status);
}

MutantIdentity IdentityOf(const PlannedMutant &planned) {
  return {.language = planned.language,
          .key = planned.mutant.key,
          .nth = planned.mutant.nth};
}

std::string MutantsJson(std::span<const PlannedMutant> mutants) {
  std::vector<std::string> records;
  records.reserve(mutants.size());
  for (const PlannedMutant &planned : mutants) {
    JsonObject out;
    AddMutant(planned, out);
    records.push_back(out.ToString());
  }
  return absl::StrCat(JsonArray(records), "\n");
}

absl::StatusOr<std::vector<PlannedMutant>> ParseMutants(std::string_view json) {
  return ParseRecords<PlannedMutant>(json, MutantFrom);
}

std::string ResultsJson(std::span<const MutantResult> results) {
  std::vector<std::string> records;
  records.reserve(results.size());
  for (const MutantResult &result : results) {
    records.push_back(ResultJson(result));
  }
  return absl::StrCat(JsonArray(records), "\n");
}

absl::StatusOr<std::vector<MutantResult>> ParseResults(std::string_view json) {
  return ParseRecords<MutantResult>(json, ResultFrom);
}

}  // namespace dcfs
