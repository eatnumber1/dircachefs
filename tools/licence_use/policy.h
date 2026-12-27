// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What docs/rules/licenses/lgpl-header-layouts.md requires of the headers
// under the LGPL that the shipped binary is compiled against, on the rows of
// header_uses.h and on the sources. Each check gives one refusal per finding.
#ifndef DCFS_TOOLS_LICENCE_USE_POLICY_H_
#define DCFS_TOOLS_LICENCE_USE_POLICY_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "groundrules/refusal.h"

namespace dcfs {

// Every use in `rows` is one that section 5 of LGPL 2.1 leaves unrestricted: a
// structure, an enumeration, a type or an enumerator, or a macro or an inline
// function of ten lines or less; and no header under the GPL is included. A
// row that cannot be read is refused too.
std::vector<Refusal> CheckHeaderUses(std::string_view rows);

struct SourceText {
  // From the runfiles' root: a fetched repository's file is `../REPO/PATH`.
  std::string path;
  std::string text;
};

// Of the sources that a binary is built from, headers and all, none has a
// notice of the GPL, and one of the LGPL is only on a header of a repository
// that gives the binary nothing to link.
std::vector<Refusal> CheckNotices(std::span<const SourceText> sources);

// The archives (http_archive's `name`) that the LGPL headers of `rows` are of.
absl::btree_set<std::string> LgplArchives(std::string_view rows);

// `archive` is fetched as it was published: `module_bazel` has no patch of it
// and no command that is run over it.
std::vector<Refusal> CheckUnpatched(std::string_view archive,
                                    std::string_view module_bazel);

// `source`, a C or C++ file of the repository, defines none of the structures,
// macros and functions that a `defines` row of `rows` names.
std::vector<Refusal> CheckNoCopies(std::string_view rows,
                                   const SourceText &source);

}  // namespace dcfs

#endif  // DCFS_TOOLS_LICENCE_USE_POLICY_H_
