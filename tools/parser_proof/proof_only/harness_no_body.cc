// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A call of a function that nothing defines, for crux-llvm: what a proof over a
// module of only what is needed (bitcode.bzl) must not pass over in silence.
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

bool NobodyDefinesThis();

}  // namespace dcfs

int main() {
  if (!dcfs::NobodyDefinesThis()) dcfs::Check(true, "reached");
  return 0;
}
