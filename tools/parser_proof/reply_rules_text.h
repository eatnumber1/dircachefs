// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_PARSER_PROOF_REPLY_RULES_TEXT_H_
#define TOOLS_PARSER_PROOF_REPLY_RULES_TEXT_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The text of reply_rules.h for `table` (tools/fuse_extract/table.txt): what
// the kernel's write of an answer (fs/fuse/dev.c:fuse_dev_do_write) refuses,
// each condition as the kernel's source has it, as a function of what the
// condition is about; a condition that any of the kernels has is one, but for
// the one that is of the answers to an INTERRUPT. An error, not a header, for a
// row this cannot read, for a kernel of the table with no condition, and for
// one whose rules that a person read are not the four that the proof knows:
// each would be a rule that the proof never sees.
absl::StatusOr<std::string> ReplyRulesHeader(std::string_view table);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_REPLY_RULES_TEXT_H_
