// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/rotation.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "re2/re2.h"
#include "simdjson.h"
#include "tools/directories.h"
#include "tools/mutation/json_text.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/report.h"
#include "tools/mutation/selection.h"
#include "tools/mutation/sha256.h"

namespace dcfs {
namespace {

struct ShardFiles {
  std::string result = {};
  std::string manifest = {};
};
// By the shard's number, for each number of shards that a file names.
using LanguageShards = absl::btree_map<int, absl::btree_map<int, ShardFiles>>;

absl::StatusOr<LanguageShards> ShardFilesOf(const std::string &directory,
                                            MutantLanguage language) {
  static const absl::NoDestructor<RE2> kPattern(
      R"(rotation-(cpp|tla)-(\d+)of(\d+)(\.manifest)?\.json)");
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListNames(directory));
  LanguageShards shards;
  for (const std::string &name : names) {
    std::string of;
    int part = 0;
    int count = 0;
    std::string manifest;
    if (!RE2::FullMatch(name, *kPattern, &of, &part, &count, &manifest) ||
        of != LanguageName(language)) {
      continue;
    }
    ShardFiles &files = shards[count][part];
    (manifest.empty() ? files.result : files.manifest) =
        absl::StrCat(directory, "/", name);
  }
  return shards;
}

// The shards of a language have made one list, and their parts tile it.
std::vector<std::string> TilingProblems(
    std::string_view language, std::span<const ShardManifest> manifests) {
  // chosen: enough of a digest to tell two lists apart.
  constexpr size_t kShortDigest = 12;
  absl::btree_set<std::pair<size_t, std::string>> lists;
  absl::btree_set<MutantIdentity> covered;
  size_t doubled = 0;
  for (const ShardManifest &manifest : manifests) {
    lists.emplace(manifest.list_size, manifest.list_digest);
    for (const MutantIdentity &identity : manifest.mutants) {
      if (!covered.insert(identity).second) ++doubled;
    }
  }
  if (lists.size() > 1) {
    std::vector<std::string> each;
    for (const auto &[size, digest] : lists) {
      each.push_back(absl::StrCat(size, " mutants, digest ",
                                  digest.substr(0, kShortDigest)));
    }
    return {absl::StrCat("the ", language,
                         " shards disagree on the group's list (",
                         absl::StrJoin(each, "; "),
                         "): they did not generate the same mutants")};
  }
  std::vector<std::string> problems;
  if (doubled > 0) {
    problems.push_back(
        absl::StrCat(doubled, " ", language, " mutants are in two slices"));
  }
  if (!lists.empty() && covered.size() != lists.begin()->first) {
    problems.push_back(absl::StrCat("the ", language, " slices hold ",
                                    covered.size(), " of the group's ",
                                    lists.begin()->first, " mutants"));
  }
  return problems;
}

// How many of the mutants have no result.
size_t MissingFrom(std::span<const MutantResult> results,
                   std::span<const MutantIdentity> expected) {
  absl::btree_set<MutantIdentity> have;
  for (const MutantResult &result : results) {
    have.insert(IdentityOf(result.planned));
  }
  return static_cast<size_t>(
      absl::c_count_if(expected, [&](const MutantIdentity &identity) {
        return !have.contains(identity);
      }));
}

absl::Status ReadLanguage(const std::string &directory, MutantLanguage language,
                          ShardResults &out) {
  std::string_view name = LanguageName(language);
  ASSIGN_OR_RETURN(LanguageShards by_count, ShardFilesOf(directory, language));
  if (by_count.empty()) {
    out.problems.push_back(
        absl::StrCat("no shard of ", name, " reported at all"));
    return absl::OkStatus();
  }
  if (by_count.size() > 1) {
    std::vector<int> counts;
    for (const auto &[count, shards] : by_count) counts.push_back(count);
    out.problems.push_back(absl::StrCat(
        "the ", name,
        " shards disagree on their number: ", absl::StrJoin(counts, ", ")));
    return absl::OkStatus();
  }
  auto &[count, shards] = *by_count.begin();
  std::vector<ShardManifest> manifests;
  for (int part = 1; part <= count; ++part) {
    const ShardFiles &files = shards[part];
    std::string shard = absl::StrCat(name, " shard ", part, " of ", count);
    if (files.manifest.empty()) {
      out.problems.push_back(absl::StrCat(shard, " never started"));
      continue;
    }
    ASSIGN_OR_RETURN(std::string manifest, ReadFileToString(files.manifest));
    ASSIGN_OR_RETURN(manifests.emplace_back(), ParseManifest(manifest));
    std::vector<MutantResult> results;
    if (!files.result.empty()) {
      ASSIGN_OR_RETURN(std::string json, ReadFileToString(files.result));
      ASSIGN_OR_RETURN(results, ParseResults(json));
    }
    const std::vector<MutantIdentity> &expected = manifests.back().mutants;
    if (size_t missing = MissingFrom(results, expected); missing > 0) {
      out.problems.push_back(absl::StrCat(shard, " is missing ", missing,
                                          " of its ", expected.size(),
                                          " mutants"));
    }
    absl::c_move(results, std::back_inserter(out.results));
  }
  absl::c_move(TilingProblems(name, manifests),
               std::back_inserter(out.problems));
  return absl::OkStatus();
}

using Survivors = absl::btree_map<MutantIdentity, const MutantResult *>;

Survivors SurvivorsOf(std::span<const MutantResult> results) {
  Survivors survivors;
  for (const MutantResult &result : results) {
    if (result.status == MutantStatus::kSurvived) {
      survivors.emplace(IdentityOf(result.planned), &result);
    }
  }
  return survivors;
}

// Those of `some` that are not in `others`, a line for each, by their place.
std::vector<std::string> LinesOfOthers(const Survivors &some,
                                       const Survivors &others) {
  std::vector<const MutantResult *> alone;
  for (const auto &[identity, result] : some) {
    if (!others.contains(identity)) alone.push_back(result);
  }
  absl::c_stable_sort(alone, [](const MutantResult *absl_nonnull a,
                                const MutantResult *absl_nonnull b) {
    const Mutant &x = a->planned.mutant;
    const Mutant &y = b->planned.mutant;
    return std::tie(x.file, x.line, x.op) < std::tie(y.file, y.line, y.op);
  });
  std::vector<std::string> lines;
  lines.reserve(alone.size());
  for (const MutantResult *result : alone) {
    lines.push_back(absl::StrCat("- ", SurvivorLine(*result)));
  }
  return lines;
}

std::string Comparison(const RotationInput &input) {
  std::string group = absl::StrCat("group ", input.group.part);
  std::string text = absl::StrCat("### Against the last run of ", group);
  Survivors now = SurvivorsOf(input.shards.results);
  Survivors then;
  if (!input.shards.problems.empty()) {
    now.clear();
    absl::StrAppend(&text,
                    "\n\nNot compared: this run is incomplete, and its missing "
                    "mutants would all read as gone.\n\n");
  } else if (!input.previous.has_value()) {
    absl::StrAppend(&text, "\n\nNo earlier completed run of ", group,
                    " has an artifact (a first run, or the earlier one "
                    "expired), so nothing is compared.\n\n");
  } else {
    then = SurvivorsOf(*input.previous);
    absl::StrAppend(
        &text, " (",
        input.previous_label.empty() ? "date unknown" : input.previous_label,
        ")\n\n");
  }
  std::vector<std::string> added = LinesOfOthers(now, then);
  std::vector<std::string> gone = LinesOfOthers(then, now);
  absl::StrAppend(&text, "#### New survivors (", added.size(), ")\n\n",
                  LinesText(added), "\n#### Survivors gone (", gone.size(),
                  "): killed now, or their code changed\n\n", LinesText(gone),
                  "\n#### Standing survivors: ", now.size() - added.size(),
                  "\n\n");
  return text;
}

absl::StatusOr<MutantIdentity> ParseIdentity(simdjson::dom::element json) {
  std::string_view language;
  std::string_view key;
  int64_t nth = 0;
  std::optional<MutantLanguage> named;
  if (json.at_pointer("/0").get(language) == simdjson::SUCCESS) {
    named = LanguageNamed(language);
  }
  if (!named.has_value() ||
      json.at_pointer("/1").get(key) != simdjson::SUCCESS ||
      json.at_pointer("/2").get(nth) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder()
           << "a mutant of a manifest is not [language, key, nth]";
  }
  return MutantIdentity{.language = *named,
                        .key = std::string(key),
                        .nth = static_cast<int>(nth)};
}

}  // namespace

ShardManifest ManifestOf(std::span<const PlannedMutant> mine,
                         std::span<const PlannedMutant> list) {
  ShardManifest manifest = {.mutants = {}, .list_size = list.size()};
  for (const PlannedMutant &planned : mine) {
    manifest.mutants.push_back(IdentityOf(planned));
  }
  std::string text;
  for (const PlannedMutant &planned : list) {
    absl::StrAppend(&text, LanguageName(planned.language), "|",
                    planned.mutant.key, "|", planned.mutant.nth, "|",
                    planned.mutant.start, "|", planned.mutant.end, "\n");
  }
  manifest.list_digest = Sha256Hex(text);
  return manifest;
}

std::string ManifestJson(const ShardManifest &manifest) {
  std::vector<std::string> mutants;
  mutants.reserve(manifest.mutants.size());
  for (const MutantIdentity &identity : manifest.mutants) {
    mutants.push_back(
        absl::StrCat("[", JsonString(LanguageName(identity.language)), ", ",
                     JsonString(identity.key), ", ", identity.nth, "]"));
  }
  JsonObject out;
  out.AddJson("mutants", JsonArray(mutants));
  out.AddNumber("group_size", static_cast<int64_t>(manifest.list_size));
  out.AddText("group_digest", manifest.list_digest);
  return absl::StrCat(out.ToString(), "\n");
}

absl::StatusOr<ShardManifest> ParseManifest(std::string_view json) {
  simdjson::dom::parser parser;
  simdjson::dom::element root;
  simdjson::dom::array mutants;
  uint64_t size = 0;
  std::string_view digest;
  if (parser.parse(json.data(), json.size()).get(root) != simdjson::SUCCESS ||
      root.at_key("mutants").get(mutants) != simdjson::SUCCESS ||
      root.at_key("group_size").get(size) != simdjson::SUCCESS ||
      root.at_key("group_digest").get(digest) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "not the manifest of a shard";
  }
  ShardManifest manifest = {
      .mutants = {}, .list_size = size, .list_digest = std::string(digest)};
  for (simdjson::dom::element mutant : mutants) {
    ASSIGN_OR_RETURN(manifest.mutants.emplace_back(), ParseIdentity(mutant));
  }
  return manifest;
}

absl::StatusOr<ShardResults> ReadShards(
    const std::string &directory, std::span<const MutantLanguage> languages) {
  ShardResults out;
  for (MutantLanguage language : languages) {
    RETURN_IF_ERROR(ReadLanguage(directory, language, out));
  }
  auto errors = absl::c_count_if(out.results, [](const MutantResult &result) {
    return result.status == MutantStatus::kError;
  });
  if (errors > 0) {
    out.problems.push_back(
        absl::StrCat(errors, " mutants ended in a tooling error"));
  }
  return out;
}

absl::StatusOr<GroupResults> ReadGroups(const std::string &directory,
                                        int groups) {
  GroupResults out;
  for (int group = 1; group <= groups; ++group) {
    std::string own = absl::StrCat(directory, "/", group);
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListNames(own));
    if (!absl::c_contains(names, "group.json")) continue;
    ASSIGN_OR_RETURN(std::string json,
                     ReadFileToString(absl::StrCat(own, "/group.json")));
    ASSIGN_OR_RETURN(out[group], ParseResults(json));
  }
  return out;
}

std::string RotationReport(const RotationInput &input) {
  std::string report =
      absl::StrCat("## Mutation rotation: group ", input.group.part, " of ",
                   input.group.count, "\n\n");
  if (!input.shards.problems.empty()) {
    absl::StrAppend(&report, "**Incomplete, so this run is red:**\n\n");
    for (const std::string &problem : input.shards.problems) {
      absl::StrAppend(&report, "- ", problem, "\n");
    }
    absl::StrAppend(&report, "\n");
  }
  using Titled = std::pair<MutantLanguage, std::string_view>;
  for (auto [language, title] : {Titled(MutantLanguage::kCpp, "C++"),
                                 Titled(MutantLanguage::kTla, "TLA+")}) {
    std::vector<MutantResult> mine;
    absl::c_copy_if(input.shards.results, std::back_inserter(mine),
                    [&](const MutantResult &result) {
                      return result.planned.language == language;
                    });
    absl::StrAppend(&report, "### ", title, "\n\n", SummaryTable(mine), "\n\n");
  }
  absl::StrAppend(
      &report,
      "TLA+ survivors of the small tier are candidates, not gaps: the medium "
      "and large tests may still kill them (of 20 drawn on 2026-12-24, 14 "
      "were).\n\n",
      Comparison(input), "The full list is in the artifact `mutation-group-",
      input.group.part, "-survivors`.\n\nThe badge rests on ",
      input.groups_with_results, " of ", input.group.count, " groups.\n");
  return report;
}

std::optional<std::string> BadgeInput(const GroupResults &groups, int count) {
  std::vector<MutantResult> cpp;
  std::vector<int> present;
  for (const auto &[group, results] : groups) {
    present.push_back(group);
    absl::c_copy_if(results, std::back_inserter(cpp),
                    [](const MutantResult &result) {
                      return result.planned.language == MutantLanguage::kCpp;
                    });
  }
  if (cpp.empty()) return std::nullopt;
  return absl::StrCat("## Mutation results\n\n", SummaryTable(cpp),
                      "\n\nRests on ", present.size(), " of ", count,
                      " groups: ", absl::StrJoin(present, ", "), ".\n");
}

}  // namespace dcfs
