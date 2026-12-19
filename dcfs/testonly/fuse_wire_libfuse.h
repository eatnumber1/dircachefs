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

#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "dcfs/testonly/fuse_wire_cases.h"

namespace dcfs {

// Every case as libfuse encodes it, in FuseWireEncodings()'s order and
// form.
absl::StatusOr<GoldenSet> LibfuseEncodings();

// A request as the kernel sends it, and what libfuse hands dcfs's op for
// it, as Describe (fuse_wire_cases.h) spells a decoded request.
struct DecodeCase {
  std::string name;
  std::string message;
  std::string libfuse;
};

// One message of every opcode dcfs serves (but INIT and INTERRUPT, which
// libfuse handles itself and hands no op), decoded by libfuse in a session
// whose INIT was the newest tested kernel's.
absl::StatusOr<std::vector<DecodeCase>> LibfuseDecodings();

// The ops dcfs fills (MakeFuseOps) and the ops LibfuseDecodings records,
// by fuse_lowlevel_ops member name: the decode differential covers dcfs's
// ops only while the two are the same set.
std::vector<std::string> MakeFuseOpsMembers();
std::vector<std::string> RecordedOps();

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FUSE_WIRE_LIBFUSE_H_
