// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// For a proof that is asked for its ends (bedrock/proof/reached_end.h): the
// check of the harnesses, over that of io_stubs.cc, and the function that crux
// runs in place of their main.
#include "absl/base/nullability.h"
#include "bedrock/proof/reached_end.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

constinit Ends g_ends;

}  // namespace

int HarnessMain() __asm__("main");

// (Its symbol is the `entry` of proofs.bzl, call_run.)
// NOLINTNEXTLINE(misc-use-internal-linkage): crux starts it, by that name.
[[gnu::used]] void ProveWithEnds() __asm__("proof_with_ends");
void ProveWithEnds() {
  HarnessMain();
  g_ends.Ask();
}

void Check(bool condition, const void *absl_nonnull what) {
  g_ends.Check(condition, what);
}

}  // namespace dcfs
