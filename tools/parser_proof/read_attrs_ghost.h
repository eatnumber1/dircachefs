// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How far a read of an object's attributes is (read_attrs_stubs.cc).
#ifndef TOOLS_PARSER_PROOF_READ_ATTRS_GHOST_H_
#define TOOLS_PARSER_PROOF_READ_ATTRS_GHOST_H_

namespace dcfs {

// The parts that were carried out of the read that is under way: 0 where none
// is, as a request must leave it.
extern int g_attrs_read_parts __asm__("proof_attrs_read_parts");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_READ_ATTRS_GHOST_H_
