// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_RELEASE_NOTICES_H_
#define TOOLS_RELEASE_NOTICES_H_

// THIRD_PARTY_NOTICES.md of a release (docs/licenses.md, "Obligations if a
// dcfs binary is shipped"), generated from data a check ties to the link
// graph: the components file (components.txt) names what the binary holds and
// where its licence texts are, the versions come from the SBOM that the build
// generates from the pins, the licence of what the link graph holds from
// tools/licenses.json, and the texts from the files of the pinned archives,
// verbatim in code fences, each fence longer than any run of backticks in
// its text so that the text cannot close it.
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/statusor.h"

namespace dcfs {

// One row of components.txt:
//   SBOM-NAME | DISPLAY NAME | LINKED-REPO | LICENCE | NOTE | TEXT, TEXT...
// LINKED-REPO is the canonical name of the repository in //dcfs:linked_deps
// (`abseil-cpp+`), or a package of this repository under //third_party (code
// we carry, `//third_party/linux_uapi`), or several of them joined by commas,
// or `-` for a component the toolchain brings in (it is in no label of the
// graph). LICENCE is empty for a linked repository: it is
// tools/licenses.json's. NOTE may be empty. A TEXT is the name of a file the
// build passes in.
struct Component {
  std::string sbom_name;
  std::string display_name;
  std::vector<std::string> linked_repos;
  std::string licence;
  std::string note;
  std::vector<std::string> texts;
};

absl::StatusOr<std::vector<Component>> ParseComponents(std::string_view text);

// The version of each component of a CycloneDX document, by name.
absl::StatusOr<absl::flat_hash_map<std::string, std::string>> SbomVersions(
    std::string_view cyclonedx_json);

// The `decl` of tools/licenses.json: the SPDX id of a label prefix.
absl::StatusOr<absl::flat_hash_map<std::string, std::string>> LicenceDecls(
    std::string_view licenses_json);

// The repositories (canonical names) that tools/licenses.json exempts as
// carrying no linked code: Bazel's tools, platforms, rules_cc.
// The declared licence of each whole repository of tools/licenses.json's
// `decl`, by canonical name (`@@abseil-cpp+` is `abseil-cpp+`).
absl::StatusOr<absl::flat_hash_map<std::string, std::string>> RepoLicences(
    std::string_view licenses_json);

absl::StatusOr<absl::flat_hash_set<std::string>> ExemptRepos(
    std::string_view licenses_json);

// The external repositories (canonical names, as `abseil-cpp+`) of a
// //dcfs:linked_deps listing, and the packages of this repository under
// //third_party (`//third_party/linux_uapi`): code we carry that has no
// repository name.
absl::flat_hash_set<std::string> LinkedRepos(std::string_view linked_deps);

// What a notices file is made of.
struct NoticesInput {
  std::vector<Component> components;
  // Version of each component, by SBOM name (SbomVersions of the shipped and
  // the test-only documents).
  absl::flat_hash_map<std::string, std::string> versions = {};
  // Licence of a linked repository, by canonical name (the first of a
  // component's, which has one).
  absl::flat_hash_map<std::string, std::string> repo_licences = {};
  // Text files by name, as components.txt names them.
  absl::flat_hash_map<std::string, std::string> texts = {};
  // The head of the file, with {{VERSION}} (dcfs's), {{TABLE}}, {{GLIBC}} and
  // {{GLIBC_UPSTREAM}} to fill in.
  std::string head;
  std::string dcfs_version;
};

// The notices file, or why it cannot be made: a component with no version, no
// licence or a text that was not passed in.
absl::StatusOr<std::string> MakeNotices(const NoticesInput &input);

// The ways the components and the link graph disagree, as sentences; none
// when every repository of `linked_deps` that is not exempt has a component,
// every component's repository is linked, and every component of the shipped
// SBOM has a row.
std::vector<std::string> CheckComponents(
    const std::vector<Component> &components,
    const absl::flat_hash_set<std::string> &linked_repos,
    const absl::flat_hash_set<std::string> &exempt,
    const absl::flat_hash_set<std::string> &shipped_sbom_names);

// The versions of the components of the shipped and the test-only SBOMs, and
// the names in the shipped one. A name in both has the shipped version.
struct Sboms {
  absl::flat_hash_map<std::string, std::string> versions = {};
  absl::flat_hash_set<std::string> shipped_names;
};
absl::StatusOr<Sboms> ReadSboms(std::string_view shipped_json,
                                std::string_view testonly_json);

// Everything the bundle tool refuses before it makes the notices: the ways
// `components` and the link graph, tools/licenses.json's exemptions and the
// shipped SBOM disagree (CheckComponents), or an input that cannot be read.
std::vector<std::string> CheckInputs(const std::vector<Component> &components,
                                     std::string_view linked_deps,
                                     std::string_view licenses_json,
                                     const Sboms &sboms);

// `text` in a fence that its own content cannot close.
std::string Fenced(std::string_view text);

}  // namespace dcfs

#endif  // TOOLS_RELEASE_NOTICES_H_
