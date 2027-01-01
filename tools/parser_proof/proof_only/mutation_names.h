// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a stand-in for a function that changes an object asks of the Mutation
// that it is given.
#ifndef TOOLS_PARSER_PROOF_PROOF_ONLY_MUTATION_NAMES_H_
#define TOOLS_PARSER_PROOF_PROOF_ONLY_MUTATION_NAMES_H_

#include <cstdint>

#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// `mutation`, under which `id` is changed, names it and has not ended: one that
// ended names nothing. (Counted without a branch: of a search clang makes a
// value that must not be looked at, which crux does.)
inline void CheckNames(const Mutation &mutation, InodeId id) {
  int64_t found = 0;
  for (InodeId each : mutation.Ids()) found += static_cast<int64_t>(each == id);
  Check(found > 0, "under-no-mutation");
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PROOF_ONLY_MUTATION_NAMES_H_
