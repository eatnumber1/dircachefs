// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The deny list of the shipped binary (tools/banned_symbols.txt, whose format
// is that of @bedrock//tools/banned_symbols:banned_symbols.h) against the
// settings russ approved (tools/approved_settings.txt).
#ifndef DCFS_TOOLS_DENY_LIST_SETTINGS_H_
#define DCFS_TOOLS_DENY_LIST_SETTINGS_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/banned_symbols/banned_symbols.h"

namespace dcfs {

// Begins the reason of an allow line for an object that names `environ` only to
// hand it to a program that it runs.
inline constexpr std::string_view kPassThrough =
    "pass-through to a child's exec (russ, 2026-12-22)";

// Where `list` and the text of tools/approved_settings.txt disagree: an allow
// line for a symbol that reads the environment names no `env` row or one that
// is not there, or an input's class has no `class` row. An `env` row needs no
// allow line: what reads it may be in the source only.
std::vector<std::string> SettingsProblems(const bedrock::DenyList &list,
                                          std::string_view settings);

}  // namespace dcfs

#endif  // DCFS_TOOLS_DENY_LIST_SETTINGS_H_
