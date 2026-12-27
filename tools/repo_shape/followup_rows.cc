// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/followup_rows.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/civil_time.h"
#include "re2/re2.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr std::string_view kDirectory = "docs/plan/followups/";

// Who can own an open row: a session that docs/plan/followups/README.md names,
// or russ.
constexpr std::array<std::string_view, 4> kOwners = {"Integration", "Product",
                                                     "Mechanization", "russ"};

bool IsRowId(std::string_view text) {
  static const absl::NoDestructor<RE2> kId(R"(F\d+)");
  return RE2::FullMatch(text, *kId);
}

// Whether `text` is YYYY-MM-DD and that day exists.
bool IsDay(std::string_view text) {
  static const absl::NoDestructor<RE2> kDay(R"((\d{4})-(\d{2})-(\d{2}))");
  int year = 0;
  int month = 0;
  int day = 0;
  if (!RE2::FullMatch(text, *kDay, &year, &month, &day)) return false;
  // CivilDay makes a day that does not exist into one of another month.
  return absl::CivilDay(year, month, day).month() == month;
}

struct Trigger {
  std::string_view form;  // merged, closed or date; empty for free text
  std::string_view value;
  std::string_view rest;  // what follows the value
};

Trigger ParseTrigger(std::string_view text) {
  static const absl::NoDestructor<RE2> kForm(
      R"((merged|closed|date):(\S*)(.*))");
  Trigger trigger;
  RE2::FullMatch(text, *kForm, &trigger.form, &trigger.value, &trigger.rest);
  return trigger;
}

bool IsValueOf(std::string_view form, std::string_view value) {
  static const absl::NoDestructor<RE2> kStep(R"(\d+(?:\.\d+)?[0-9A-Za-z-]*)");
  if (form == "merged") return RE2::FullMatch(value, *kStep);
  if (form == "closed") return IsRowId(value);
  return IsDay(value);
}

// What is wrong with a trigger, but for a row that it names and that is not
// there, or empty.
std::string TriggerDefect(std::string_view text) {
  static const absl::NoDestructor<RE2> kNote(R"((?:\s+\(.*\))?)");
  Trigger trigger = ParseTrigger(text);
  if (trigger.form.empty()) return "";
  if (!RE2::FullMatch(trigger.rest, *kNote)) {
    return absl::StrCat("has the trigger `", text, "`, which is not ",
                        trigger.form, ":VALUE with an optional (note)");
  }
  if (IsValueOf(trigger.form, trigger.value)) return "";
  return absl::StrCat("has the trigger `", text, "`, where `", trigger.value,
                      "` is no value of ", trigger.form);
}

// What is wrong with the fields of `row`.
std::vector<std::string> FieldDefects(const FollowupRow &row) {
  std::vector<std::string> defects;
  if (!IsDay(row.date)) {
    defects.push_back(
        absl::StrCat("has the date `", row.date, "`, not a YYYY-MM-DD"));
  }
  if (row.owner.empty()) {
    defects.emplace_back("has no owner");
  } else if (IsOpenStatus(row.status) &&
             !absl::c_contains(kOwners, row.owner)) {
    defects.push_back(absl::StrCat("is open and its owner is `", row.owner,
                                   "`, not one of ",
                                   absl::StrJoin(kOwners, ", ")));
  }
  std::string trigger = TriggerDefect(row.trigger);
  if (!trigger.empty()) defects.push_back(std::move(trigger));
  return defects;
}

// Adds the row of the file `name`, whose text is `text`, to `rows`, and returns
// what is wrong with it.
std::vector<std::string> ReadRow(
    std::string_view name, std::optional<std::string_view> text,
    absl::btree_map<std::string, FollowupRow> &rows) {
  constexpr size_t kFields = 6;
  std::string_view id = name;
  if (!absl::ConsumeSuffix(&id, ".tsv") || !IsRowId(id) || !text.has_value()) {
    return {"is no row: a row is a UTF-8 file with the name F<number>.tsv"};
  }
  if (text->empty() || text->find('\n') != text->size() - 1) {
    return {"does not hold one line that ends in a newline"};
  }
  std::vector<std::string> fields =
      absl::StrSplit(absl::StripSuffix(*text, "\n"), '\t');
  if (fields.front() != id) {
    return {absl::StrCat("holds the row `", fields.front(),
                         "`: the id of a row is the name of its file")};
  }
  if (fields.size() != kFields) {
    return {absl::StrCat("has ", fields.size(), " fields, not ", kFields)};
  }
  std::array<std::string, kFields> all;
  absl::c_move(fields, all.begin());
  auto &[unused_id, date, owner, trigger, unused_text, status] = all;
  FollowupRow row = {.date = std::move(date),
                     .owner = std::move(owner),
                     .trigger = std::move(trigger),
                     .status = std::move(status)};
  std::vector<std::string> defects = FieldDefects(row);
  rows[std::string(id)] = std::move(row);
  return defects;
}

}  // namespace

bool IsOpenStatus(std::string_view status) {
  static const absl::NoDestructor<RE2> kWord(R"(\s*([A-Za-z]*))");
  std::string_view word;
  RE2::PartialMatch(status, *kWord, &word);
  return word.empty() || absl::EqualsIgnoreCase(word, "open");
}

Followups ReadFollowups(const SourceTree &tree) {
  Followups followups;
  for (const auto &[path, unused] : tree.files()) {
    std::string_view name = path;
    if (!absl::ConsumePrefix(&name, kDirectory) || name == "README.md" ||
        name == "BUILD.bazel") {
      continue;
    }
    for (std::string &what : ReadRow(name, tree.Text(path), followups.rows)) {
      followups.defects.push_back({.path = path, .what = std::move(what)});
    }
  }
  for (const auto &[id, row] : followups.rows) {
    Trigger trigger = ParseTrigger(row.trigger);
    if (trigger.form != "closed" || !TriggerDefect(row.trigger).empty() ||
        followups.rows.contains(trigger.value)) {
      continue;
    }
    followups.defects.push_back(
        {.path = absl::StrCat(kDirectory, id, ".tsv"),
         .what = absl::StrCat("has the trigger `", row.trigger,
                              "`, which names no row")});
  }
  return followups;
}

}  // namespace dcfs
