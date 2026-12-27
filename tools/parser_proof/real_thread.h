// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The calling thread's credentials, for a PROVED_TEST
// (bedrock/proof/proved_test.h) of what changes them. Under gtest the thread is
// a real one, and the kernel says (real_thread_native.cc); in a proof it is the
// one that the stand-ins for the kernel's calls keep (credential_stubs.cc).
#ifndef TOOLS_PARSER_PROOF_REAL_THREAD_H_
#define TOOLS_PARSER_PROOF_REAL_THREAD_H_

#include "tools/kernel_proof/credential_calls.h"

namespace dcfs {

// Natively only the group and the umask change: the rest must be so already.
void SetThread(const CredentialThread &thread);
CredentialThread ThreadNow();

// The errno of the first call that the kernel refused though it could have done
// it, or 0. In a proof it may refuse each; a real one is taken to have the
// memory.
int FirstRefusal();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_REAL_THREAD_H_
