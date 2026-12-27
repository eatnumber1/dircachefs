// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of the settings that the shipped binaries read.
#ifndef DCFS_TOOLS_REPO_SHAPE_SETTINGS_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_SETTINGS_CHECKS_H_

#include <string_view>
#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

inline constexpr std::string_view kSettingsList = "tools/approved_settings.txt";
inline constexpr std::string_view kBannedSymbolsList =
    "tools/banned_symbols.txt";

// A setting that a source of `shipped` reads has a row in the list of `tree`,
// `setting | approver and date | reason`, and a row names a setting that is
// read, unless it is a `class` row. The product reads no variable whose name no
// row can say; a source whose object tools/banned_symbols.txt allows `environ`
// for a child may name it once.
//
// Not seen: a file that dcfs reads, a wrapper that is given a name other than
// as a literal, and what the C library reads itself, whose sources are not
// among the shipped ones.
std::vector<Refusal> ApprovedSettings(const SourceTree &tree,
                                      const SourceTree &shipped);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_SETTINGS_CHECKS_H_
