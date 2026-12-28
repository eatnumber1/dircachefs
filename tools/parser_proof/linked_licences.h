// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether the source files linked into a proof's module go together: a module
// with code of the kernel is under GPL-2.0-only, and one with code of dcfs
// under dcfs's licence, which the GPL does not go with. A file that both may
// have offers both licences.
#ifndef DCFS_TOOLS_PARSER_PROOF_LINKED_LICENCES_H_
#define DCFS_TOOLS_PARSER_PROOF_LINKED_LICENCES_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/statusor.h"
#include "absl/types/span.h"

namespace dcfs {

// What a module is linked with.
enum class ModuleSide { kKernel, kDcfs };

// The SPDX expression of each file or repository.
struct DeclaredLicences {
  // By path, the files of this repository that are not under dcfs's licence
  // alone (tools/third_party_files.txt, which repo_shape holds to the files'
  // own headers).
  absl::flat_hash_map<std::string, std::string> files;
  // By the name before `//` in a label, the other repositories (`decl` of
  // tools/licenses.json).
  absl::flat_hash_map<std::string, std::string> repositories;
  // The labels of the single files of other repositories whose use is
  // unrestricted (`exempt` of tools/licenses.json): headers under the LGPL, of
  // which dcfs uses what section 5 allows (//tools/licence_use:tree_test).
  absl::flat_hash_set<std::string> unrestricted;
};

absl::StatusOr<DeclaredLicences> ParseDeclaredLicences(
    std::string_view third_party_files, std::string_view licenses_json);

// A line for each of `labels` (source files, as `bazel query
// --consistent_labels` writes them) that may not be linked into a module of
// `side`: the file and its licence. Empty if all may.
std::vector<std::string> RefusedInModule(absl::Span<const std::string> labels,
                                         ModuleSide side,
                                         const DeclaredLicences &licences);

}  // namespace dcfs

#endif  // DCFS_TOOLS_PARSER_PROOF_LINKED_LICENCES_H_
