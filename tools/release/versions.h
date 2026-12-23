// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_RELEASE_VERSIONS_H_
#define TOOLS_RELEASE_VERSIONS_H_

// The two versions a release must keep equal: the module's (MODULE.bazel) and
// dcfs/version.h's kVersion, which names the bundle's files.
#include <string_view>

namespace dcfs {

// Whether the module's version and dcfs's agree: a "-dev" version is the
// coming release's (0.2.0-dev goes with 0.2.0), and a version without it must
// be the module's exactly.
bool VersionsAgree(std::string_view module_version,
                   std::string_view dcfs_version);

}  // namespace dcfs

#endif  // TOOLS_RELEASE_VERSIONS_H_
