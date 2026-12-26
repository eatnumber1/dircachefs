// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// AGENTS.md, generated: its template with the text of the rules it names, so
// that each rule is written in one place, its rule file.
#ifndef DCFS_TOOLS_AGENTS_MD_H_
#define DCFS_TOOLS_AGENTS_MD_H_

#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// `template_text` with each line `<!-- rule: TOPIC/NAME -->` replaced by a list
// item: the title of docs/rules/TOPIC/NAME.md as a link to it, and the file's
// sentences. `files` holds the rule files by path. An error is InvalidArgument
// and names the rule that is not among them, cannot be read or stands twice.
absl::StatusOr<std::string> AgentsPage(
    std::string_view template_text,
    const absl::btree_map<std::string, std::string> &files);

}  // namespace dcfs

#endif  // DCFS_TOOLS_AGENTS_MD_H_
