// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A session's INIT, DESTROY and end: which messages it answers around them,
// and when the filesystem's destroy runs, as libfuse 3.18.2 decided it
// (lib/fuse_lowlevel.c: fuse_req_opcode_sanity_ok, _do_init, _do_destroy,
// fuse_session_destroy), which is what SessionLoop must do. The outcome of
// every short sequence is recorded in dcfs/fuse_lifecycle_golden.txt.
#ifndef DCFS_TESTONLY_FUSE_LIFECYCLE_H_
#define DCFS_TESTONLY_FUSE_LIFECYCLE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// One message of a session's life: an INIT (the newest recorded kernel's
// offer), the same INIT of major 6, which both refuse with EPROTO and
// which leaves the session as it was (lib/fuse_lowlevel.c:_do_init), a
// DESTROY, or another request (a GETATTR of the root, which the filesystem
// answers ENOENT).
enum class LifecycleMessage { kInit, kRefusedInit, kDestroy, kOther };

// The kernel's uniques step by two (fs/fuse/fuse_dev_i.h: FUSE_REQ_ID_STEP,
// Linux v7.3-rc7): the lifecycle's messages are of uniques 2, 4, 6...
inline constexpr uint64_t kLifecycleUniqueStep = 2;

// chosen: four messages reach every state either side keeps (an INIT
// answered or not, Destroy run or not) and send every message in each.
inline constexpr size_t kLifecycleLongest = 4;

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

// Every sequence of the LifecycleMessage kinds of `longest` messages or
// fewer, shortest first and in a fixed order: no sampling.
std::vector<std::vector<LifecycleMessage>> EverySequence(size_t longest);

// SessionLoop fed `sequence` (ServeMessage, each message of the next
// unique), then the session's end as the daemon's (main.cc): the loop's
// Finish. Its init accepts any offer, its destroy counts, its getattr
// answers ENOENT.
absl::StatusOr<LifecycleOutcome> SessionLoopLifecycle(
    std::span<const LifecycleMessage> sequence);

// One line of dcfs/fuse_lifecycle_golden.txt: the sequence spelled, the
// replies' errors of each message, and the Destroys, at most once (a
// DESTROY after an INIT that followed a DESTROY runs libfuse's destroy
// again; no kernel sends that INIT: one per connection
// (fs/fuse/inode.c:fuse_send_init), whose DESTROY is its last message,
// fuse_conn_destroy aborting it next; Linux v7.3-rc7).
std::string LifecycleLine(std::span<const LifecycleMessage> sequence,
                          const LifecycleOutcome &outcome);

// The golden file's text for outcomes of EverySequence(kLifecycleLongest),
// in its order.
std::string LifecycleGoldenText(std::span<const LifecycleOutcome> outcomes);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FUSE_LIFECYCLE_H_
