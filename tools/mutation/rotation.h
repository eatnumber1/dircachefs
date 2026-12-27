// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rotation: each night one group of the mutants, in several jobs (shards),
// whose results this puts together and compares with the group's last run.
#ifndef DCFS_TOOLS_MUTATION_ROTATION_H_
#define DCFS_TOOLS_MUTATION_ROTATION_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/selection.h"

namespace dcfs {

// What a shard is to run. It is written before anything can fail, so that the
// report finds what a shard that died did not do.
struct ShardManifest {
  std::vector<MutantIdentity> mutants;
  // The list that the shard took its part of: shards whose lists differ did not
  // generate the same mutants.
  size_t list_size = 0;
  std::string list_digest = {};

  bool operator==(const ShardManifest &) const = default;
};

// `list` is all that `generate` wrote.
ShardManifest ManifestOf(std::span<const PlannedMutant> mine,
                         std::span<const PlannedMutant> list);
std::string ManifestJson(const ShardManifest &manifest);
absl::StatusOr<ShardManifest> ParseManifest(std::string_view json);

struct ShardResults {
  std::vector<MutantResult> results = {};
  // What is missing, cut or not of one list, and how many ended in an error.
  std::vector<std::string> problems = {};
};
// The files rotation-LANGUAGE-KofN.json and
// rotation-LANGUAGE-KofN.manifest.json of the directory. An error is one that
// cannot be read.
absl::StatusOr<ShardResults> ReadShards(
    const std::string &directory, std::span<const MutantLanguage> languages);

// The latest results of each group that has some, from DIRECTORY/K/group.json.
using GroupResults = absl::btree_map<int, std::vector<MutantResult>>;
absl::StatusOr<GroupResults> ReadGroups(const std::string &directory,
                                        int groups);

struct RotationInput {
  PartOf group;
  const ShardResults &shards;
  // The group's results of its last run, if it has had one.
  std::optional<std::span<const MutantResult>> previous = std::nullopt;
  std::string_view previous_label = {};  // which run that was
  size_t groups_with_results = 0;
};
std::string RotationReport(const RotationInput &input);

// The C++ results of every group in one table, from which the badge is made.
// None if there are none.
std::optional<std::string> BadgeInput(const GroupResults &groups, int count);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_ROTATION_H_
