// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/settings_checks.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "checks/source_tree.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/banned_symbols/banned_symbols.h"
#include "tools/deny_list_settings.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/settings_read.h"

namespace dcfs {
namespace {

constexpr Rule kKnobless("docs/rules/design/knobless.md");

// The sources, without their suffix, that hand the environment to a child:
// P/T, for an `environ` line of the object of target T of package P. A package
// of bedrock's is bedrock+/P there.
absl::btree_set<std::string> EnvironmentHanders(const bedrock::DenyList &list) {
  static const absl::NoDestructor<RE2> kObjects(R"((.+)/_objs/([^/]+)/\*)");
  absl::btree_set<std::string> sources;
  for (const bedrock::AllowLine &line : list.allows) {
    std::string package;
    std::string target;
    if (line.symbol == "environ" && line.reason.starts_with(kPassThrough) &&
        RE2::FullMatch(line.origin, *kObjects, &package, &target)) {
      sources.insert(
          absl::StrCat(absl::StripPrefix(package, "bedrock+/"), "/", target));
    }
  }
  return sources;
}

bool HandsOnEnvironment(const absl::btree_set<std::string> &handers,
                        std::string_view path) {
  return (path.ends_with(".cc") || path.ends_with(".c")) &&
         handers.contains(path.substr(0, path.rfind('.')));
}

// Where each setting is read first. A read of the product whose name is
// computed is refused.
absl::btree_map<std::string, std::string> SettingsOf(
    const SourceTree &shipped, const absl::btree_set<std::string> &handers,
    std::vector<Refusal> &refusals) {
  absl::btree_map<std::string, std::string> found;
  for (const SourceFile &source :
       FilesOf(shipped, [](std::string_view) { return true; })) {
    bool is_product = IsBelowOneOf(source.path, kProductTops);
    for (const SettingRead &read :
         SettingsReadBy(source, HandsOnEnvironment(handers, source.path))) {
      std::string where = absl::StrCat(source.path, ":", read.line);
      found.try_emplace(read.setting, where);
      if (!is_product || !read.setting.starts_with(kComputedName)) continue;
      refusals.emplace_back(
          Phrase::About(where,
                        "reads an environment variable whose name is computed, "
                        "which no row of ",
                        kSettingsList, " can name"),
          Phrase("read it by a literal name and list that name"), kKnobless);
    }
  }
  return found;
}

bool HasThreeFields(const std::vector<std::string> &row) {
  constexpr size_t kFields = 3;
  return row.size() >= kFields && !row[0].empty() && !row[1].empty() &&
         !row[2].empty();
}

// The settings that the list names, by how many rows each has.
absl::btree_map<std::string, int> ListedSettings(
    const SourceTree &tree, std::vector<Refusal> &refusals) {
  absl::btree_map<std::string, int> listed;
  for (const std::vector<std::string> &row : TableRows(tree, kSettingsList)) {
    ++listed[row[0]];
    if (HasThreeFields(row)) continue;
    refusals.emplace_back(
        Phrase::About(kSettingsList, "has a row for `", row[0],
                      "` without three non-empty fields (setting | approver "
                      "and date | reason)"),
        Phrase("write all three fields of the row"), kKnobless);
  }
  return listed;
}

}  // namespace

std::vector<Refusal> ApprovedSettings(const SourceTree &tree,
                                      const SourceTree &shipped) {
  std::vector<Refusal> refusals;
  absl::StatusOr<bedrock::DenyList> symbols = bedrock::ParseDenyList(
      kBannedSymbolsList, tree.Text(kBannedSymbolsList).value_or(""));
  if (!symbols.ok()) {
    refusals.emplace_back(
        Phrase::About(kBannedSymbolsList, "cannot be read: ",
                      symbols.status().ToString(
                          absl::StatusToStringMode::kWithNoExtraData)),
        Phrase("write its lines as its header says"), kKnobless);
    return refusals;
  }
  absl::btree_map<std::string, std::string> found =
      SettingsOf(shipped, EnvironmentHanders(*symbols), refusals);
  absl::btree_map<std::string, int> listed = ListedSettings(tree, refusals);
  for (const auto &[setting, where] : found) {
    if (listed.contains(setting)) continue;
    refusals.emplace_back(
        Phrase::About(where, "reads the setting `", setting, "`, which ",
                      kSettingsList, " does not list"),
        Phrase("decide it from what dcfs observes instead, or ask russ to "
               "approve the setting and add its row to ",
               kSettingsList),
        kKnobless);
  }
  for (const auto &[setting, rows] : listed) {
    if (rows > 1) {
      refusals.emplace_back(Phrase::About(kSettingsList, "lists `", setting,
                                          "` ", rows, " times"),
                            Phrase("keep one row for it"), kKnobless);
    }
    if (found.contains(setting) || setting.starts_with("class ")) continue;
    refusals.emplace_back(Phrase::About(kSettingsList, "lists `", setting,
                                        "`, which no shipped source reads"),
                          Phrase("remove its row"), kKnobless);
  }
  return refusals;
}

}  // namespace dcfs
