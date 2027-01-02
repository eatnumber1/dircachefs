// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "formal/spec_check/subsumed_runs.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "formal/spec_check/tlc_runs.h"

namespace dcfs {
namespace {

constexpr std::string_view kEpochModel = "formal/dcfs.tla";

// The other models with a VIEW. Of each it is counted that the view has as many
// values in a run without it as a run with it has states; the comment says
// where the numbers are.
constexpr std::string_view kCountedViews[] = {
    // formal/README.md, "What the large configurations leave out".
    "formal/nfs_removal.tla",
};

// Whether `larger` checks all that `smaller` does.
bool Subsumes(const ConfiguredRun &larger, const ConfiguredRun &smaller) {
  const TlcRun::Target &target = larger.run.target;
  auto modules = [](const TlcRun &run) {
    return absl::btree_set<std::string_view>(run.sources.begin(),
                                             run.sources.end());
  };
  if (larger.run.spec != smaller.run.spec ||
      target.outcome != smaller.run.target.outcome ||
      larger.others != smaller.others ||
      modules(larger.run) != modules(smaller.run)) {
    return false;
  }
  bool same_view = larger.view == smaller.view;
  if (target.fails) {
    if (larger.invariants != smaller.invariants ||
        larger.properties != smaller.properties || !same_view) {
      return false;
    }
  } else if (!absl::c_includes(larger.invariants, smaller.invariants) ||
             !absl::c_includes(larger.properties, smaller.properties)) {
    return false;
  }
  return larger.view.empty() ||
         (same_view && target.workers == smaller.run.target.workers);
}

}  // namespace

std::vector<std::string> SubsumedRuns(std::span<const ConfiguredRun> runs) {
  std::vector<std::string> lines;
  for (const ConfiguredRun &run : runs) {
    for (const ConfiguredRun &other : runs) {
      const std::string &name = run.run.target.name;
      const std::string &by = other.run.target.name;
      // Of two that subsume each other, the lesser name is the one to go.
      if (name == by || !Subsumes(other, run) ||
          (name > by && Subsumes(run, other))) {
        continue;
      }
      lines.push_back(absl::StrCat(
          name, " is subsumed by ", by,
          ": the same spec, constants and constraints, no fewer invariants "
          "and properties, and no VIEW or the same one; fix: delete ",
          name, ", with a Weakens line that names ", by));
    }
  }
  return lines;
}

std::vector<std::string> ViewsWithoutTheirCheck(
    std::span<const ConfiguredRun> runs) {
  constexpr std::string_view kProperty = "EpochSnapshotCurrent";
  absl::btree_set<std::string> lines;
  for (const ConfiguredRun &run : runs) {
    const std::string &config = run.run.config;
    if (run.view.empty() || absl::StrContains(config, "known_bugs/")) continue;
    if (run.run.spec != kEpochModel &&
        !absl::c_linear_search(run.run.sources, kEpochModel)) {
      if (!absl::c_linear_search(kCountedViews, run.run.spec)) {
        lines.insert(absl::StrCat(
            config, " has a VIEW, and nothing shows that the view of ",
            run.run.spec,
            " is exact; fix: count its values in a run without it, and add "
            "the model and the place of the count to kCountedViews in "
            "formal/spec_check/subsumed_runs.cc"));
      }
      if (!run.properties.empty()) {
        lines.insert(absl::StrCat(
            config, " has a VIEW and checks the temporal property ",
            *run.properties.begin(),
            "; fix: check it in a configuration with no VIEW"));
      }
      continue;
    }
    if (run.properties.contains(kProperty)) continue;
    lines.insert(absl::StrCat(config, " has a VIEW and does not check ",
                              kProperty, "; fix: add ", kProperty,
                              " to its PROPERTIES; see formal/MC.tla, "
                              "EpochView"));
  }
  return {lines.begin(), lines.end()};
}

}  // namespace dcfs
