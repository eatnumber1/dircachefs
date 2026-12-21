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
#include "dcfs/testonly/fuse_wire_cases.h"

// libfuse's session (fuse_lowlevel.h), which callers hold only by pointer.
struct fuse_session;

namespace dcfs {

// Every case as libfuse encodes it, in FuseWireEncodings()'s order and
// form.
absl::StatusOr<GoldenSet> LibfuseEncodings();

// One message of every opcode dcfs serves (but INIT and INTERRUPT, which
// libfuse handles itself and hands no op), decoded by libfuse in a session
// whose INIT was the newest tested kernel's.
absl::StatusOr<std::vector<DecodeCase>> LibfuseDecodings();

// --- A session's INIT, DESTROY and end -----------------------------------
//
// Which messages a session answers around INIT and DESTROY, and when the
// filesystem's destroy runs, as libfuse 3.18.2 decides it
// (lib/fuse_lowlevel.c: fuse_req_opcode_sanity_ok, _do_init, _do_destroy,
// fuse_session_destroy): what SessionLoop must match.

// One message of a session's life: an INIT (the newest recorded kernel's
// offer), the same INIT of major 6, which both refuse with EPROTO and
// which leaves the session as it was (lib/fuse_lowlevel.c:_do_init), a
// DESTROY, or another request (a GETATTR of the root, which the filesystem
// answers ENOENT).
enum class LifecycleMessage { kInit, kRefusedInit, kDestroy, kOther };

// The kernel's uniques step by two (fs/fuse/fuse_dev_i.h: FUSE_REQ_ID_STEP,
// Linux v7.3-rc7): the lifecycle's messages are of uniques 2, 4, 6...
inline constexpr uint64_t kLifecycleUniqueStep = 2;

// The message the kernel would send for `message`, of unique `unique`.
absl::StatusOr<std::string> LifecycleRequest(LifecycleMessage message,
                                             uint64_t unique);

// The error of each reply a message of `written` (fuse_out_header first)
// carries, in order.
std::vector<int32_t> ReplyErrors(std::span<const std::string> written);

// What a session did with a sequence of messages and then its end.
struct LifecycleOutcome {
  // For each message, the errors of the replies written while it was
  // served (ReplyErrors).
  std::vector<std::vector<int32_t>> replies;
  // How many times the filesystem's destroy ran, the end's included.
  int destroys = 0;
};

// libfuse's session fed `sequence` (fuse_session_process_buf), each message
// of the next unique, then its end (fuse_session_destroy). Its init
// accepts any offer, its destroy counts, its getattr answers ENOENT.
absl::StatusOr<LifecycleOutcome> LibfuseLifecycle(
    std::span<const LifecycleMessage> sequence);

// What a libfuse session writes, and how many times its destroy ran.
struct LifecycleCapture {
  std::vector<std::string> written;
  int destroys = 0;
};

// A libfuse session whose INIT accepts any offer, writing into `capture`,
// with no other op: the INIT SessionLoop still hands to libfuse
// (dcfs/session_loop.h). Destroyed by fuse_session_destroy.
absl::StatusOr<struct fuse_session *> InitOnlySession(
    LifecycleCapture &capture);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FUSE_WIRE_LIBFUSE_H_
