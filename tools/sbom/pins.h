// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/sbom/pins.json: the package each pin of the tree is.
#ifndef DCFS_TOOLS_SBOM_PINS_H_
#define DCFS_TOOLS_SBOM_PINS_H_

#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"

namespace dcfs {

// What the shipped binary links, at a git commit.
struct ShippedPin {
  std::string name;  // the module's, unless the entry gives another
  std::string version;
  std::string repo;
  std::string tag;  // of an http_archive, empty if no release is the commit
  std::string commit;
  std::string osv;  // whether OSV has records of it: records, no-records
  // An http_archive of MODULE.bazel, not a module. The version is then its
  // strip_prefix's.
  bool http_archive = false;
};

// A pin that only tests and tools use.
struct TestPin {
  std::string purl;
  std::string kind;
  std::string version;  // the rule that finds a repository's version
};

struct Pins {
  absl::btree_map<std::string, ShippedPin> shipped;
  absl::btree_map<std::string, ShippedPin> toolchain_runtime;
  absl::btree_set<std::string> build_only;
  // The binary Debian packages shipped in part, and which part.
  absl::btree_map<std::string, std::string> shipped_debs;
  absl::btree_map<std::string, TestPin> bazel_dep;
  absl::btree_map<std::string, TestPin> repository;
  absl::btree_map<std::string, TestPin> script;
};

absl::StatusOr<Pins> ParsePins(std::string_view json);

}  // namespace dcfs

#endif  // DCFS_TOOLS_SBOM_PINS_H_
