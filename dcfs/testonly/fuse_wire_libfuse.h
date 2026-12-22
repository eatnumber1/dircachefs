// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The golden cases of fuse_wire_cases.h as libfuse 3.18.2 encodes them: the
// encoder //dcfs:fuse_wire must equal, byte for byte, while dcfs still links
// libfuse (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 4.1).
// libfuse's reply functions run in a session of its own whose replies a
// custom writev captures (fuse_session_custom_io), fed forged requests by
// fuse_session_process_buf; no kernel and no mount are involved. Its dirent
// functions need no session.
#ifndef DCFS_TESTONLY_FUSE_WIRE_LIBFUSE_H_
#define DCFS_TESTONLY_FUSE_WIRE_LIBFUSE_H_

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "dcfs/testonly/fuse_lifecycle.h"
#include "dcfs/testonly/fuse_wire_cases.h"

namespace dcfs {

// Every case as libfuse encodes it, in FuseWireEncodings()'s order and
// form.
absl::StatusOr<GoldenSet> LibfuseEncodings();

// One message of every opcode dcfs serves (but INIT and INTERRUPT, which
// libfuse handles itself and hands no op), decoded by libfuse in a session
// whose INIT was the newest tested kernel's.
absl::StatusOr<std::vector<DecodeCase>> LibfuseDecodings();

// libfuse's session fed `sequence` (fuse_session_process_buf), each message
// of the next unique, then its end (fuse_session_destroy). Its init
// accepts any offer, its destroy counts, its getattr answers ENOENT.
absl::StatusOr<LifecycleOutcome> LibfuseLifecycle(
    std::span<const LifecycleMessage> sequence);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FUSE_WIRE_LIBFUSE_H_
