// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bills of materials of the tree's pins, for OSV-Scanner (README.md here).
//
// The shipped set is the external repositories that //dcfs:main links
// (//dcfs:linked_deps); everything else that the tree pins is test-only.
#ifndef DCFS_TOOLS_SBOM_SBOM_H_
#define DCFS_TOOLS_SBOM_SBOM_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "tools/module_file.h"
#include "tools/sbom/pins.h"

namespace dcfs {

// One package of a CycloneDX document.
struct SbomComponent {
  std::string name;
  std::string version;
  std::string purl;
  std::string repository;  // the upstream git repository; empty for none
  std::vector<std::pair<std::string, std::string>> properties;

  // The value of the first property `property`; empty if it has none.
  std::string_view Property(std::string_view property) const;
  bool IsDebian() const;
};

struct Sbom {
  std::string name;
  std::vector<SbomComponent> components;
};

struct SbomPair {
  Sbom shipped;
  Sbom testonly;
};

// The texts of the files that hold the tree's pins.
struct PinFiles {
  std::string module;          // MODULE.bazel
  std::string lock;            // MODULE.bazel.lock
  std::string debs;            // the pinned packages of the rootfs and guests
  std::string sources;         // debian_sources.tsv
  std::string bazel_launcher;  // tools/bazel: Bazelisk's version
};

// A binary Debian package, and the source package OSV knows it by.
struct DebianPackage {
  std::string binary;
  std::string source;
  std::string source_version;
  std::string release;

  friend bool operator==(const DebianPackage &,
                         const DebianPackage &) = default;
};

// The packages whose file names `debs` lists, one at the start of each line.
// `sources` is debian_sources.tsv; a package without a row is an error.
absl::StatusOr<std::vector<DebianPackage>> ReadDebianPackages(
    std::string_view debs, std::string_view sources);

// The file names of the packages that the toolchain is made of (the
// llvm_distribution call among `calls`), one a line.
std::string ToolchainDebs(std::span<const ModuleCall> calls);

// The version Bazel selected of each module (`lock` is MODULE.bazel.lock).
absl::StatusOr<absl::btree_map<std::string, std::string>> SelectedVersions(
    std::string_view lock);

// The external repositories of a list of labels, by their canonical names.
absl::btree_set<std::string> ExternalRepositories(std::string_view labels);

// Makes both documents. A pin without an entry in `pins`, an entry without a
// pin that is linked, and a version that differs are errors that say what to
// do. `graph` is //dcfs:linked_deps; without it every shipped pin counts as
// linked (//tools/sbom:sbom_test compares the pins with the graph).
absl::StatusOr<SbomPair> MakeSboms(const PinFiles &files, const Pins &pins,
                                   std::optional<std::string_view> graph);

// The pins an SBOM covers, such as `bazel_dep:re2` and `deb:libc6`.
absl::btree_set<std::string> CoveredPins(const Sbom &sbom);

// The CycloneDX document of `sbom`, and the reverse.
absl::StatusOr<std::string> FormatSbom(const Sbom &sbom);
absl::StatusOr<Sbom> ParseSbom(std::string_view json);

}  // namespace dcfs

#endif  // DCFS_TOOLS_SBOM_SBOM_H_
