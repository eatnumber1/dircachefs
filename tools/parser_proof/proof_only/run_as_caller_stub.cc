// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// RunAsCaller (dcfs/as_caller.h) for the proofs of what runs in it: refused, or
// the body once as the caller, which is what dcfs/as_caller_test.cc proves
// of the function itself.
#include <linux/capability.h>

#include <cstdint>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities root,
                         absl::FunctionRef<void()> body) {
  Check(&caller == g_io.caller, "switch-caller");
  // A write keeps CAP_FSETID: the kernel has removed what a write removes.
  Check(required.ToKernel() == uint64_t{1} << CAP_FSETID, "switch-required");
  Check(root == RootCapabilities::kTheDaemons, "switch-root");
  Check(!g_io.refused && !g_io.asked, "switch-once");
  if (Either("switch")) {
    g_io.refused = true;
    absl::Status refused = AnyErrno();
    g_io.error = StatusToErrno(refused);
    return refused;
  }
  g_io.as_caller = true;
  body();
  g_io.as_caller = false;
  return absl::OkStatus();
}

}  // namespace dcfs
