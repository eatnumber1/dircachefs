// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The ghost of a set of inode ids, for proof_only/id_set_stubs.cc.
#ifndef TOOLS_PARSER_PROOF_ID_SET_GHOST_H_
#define TOOLS_PARSER_PROOF_ID_SET_GHOST_H_

#include <cstdint>

#include "absl/base/nullability.h"

namespace dcfs {

// Whether `id` is in the set at `set`, and that it is from now on: the proof
// that links the stubs says where that is kept.
bool IsInSet(const void *absl_nonnull set, int64_t id);
void AddToSet(const void *absl_nonnull set, int64_t id);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_ID_SET_GHOST_H_
