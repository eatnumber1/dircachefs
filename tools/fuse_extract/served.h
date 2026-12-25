// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What dcfs answers and grants, for the tests that set it against the table.
#ifndef TOOLS_FUSE_EXTRACT_SERVED_H_
#define TOOLS_FUSE_EXTRACT_SERVED_H_

#include <cstdint>

namespace dcfs {

// Whether the decoder reads the arguments of `opcode`: any answer but
// UnsupportedRequest, to a header alone and to a header and a NUL.
bool Serves(uint32_t opcode);

// The INIT flags dcfs grants a kernel that offers every one. Ends the test
// where it refuses such a kernel.
uint64_t GrantedFlags();

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_SERVED_H_
