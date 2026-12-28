// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The texts that are added to an error (proof_only/added_text_stub.cc).
#ifndef TOOLS_PARSER_PROOF_ADDED_TEXT_H_
#define TOOLS_PARSER_PROOF_ADDED_TEXT_H_

#include <string_view>

namespace dcfs {

// Called with each that is not empty, in their order: a proof that links the
// stub defines it.
void NoteAdded(std::string_view text);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_ADDED_TEXT_H_
