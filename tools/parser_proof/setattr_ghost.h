// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a whole SETATTR (setattr_stubs.cc) keep for
// its harness, beside xattr_request_ghost.h, whose `xattr` is the capability
// here and whose `other` the access ACL: what is asked, what the backing
// filesystem is to be told, and what the caller was.
#ifndef TOOLS_PARSER_PROOF_SETATTR_GHOST_H_
#define TOOLS_PARSER_PROOF_SETATTR_GHOST_H_

#include <sys/types.h>

#include <cstdint>

#include "absl/base/nullability.h"
#include "bedrock/capability_set.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/open_file_slot.h"

namespace dcfs {

// The times, in seconds. The stamp that dcfs keeps for a directory is later
// than any access time of the backing filesystem's.
inline constexpr int64_t kChangedBefore = 100;
// Any time between the two: what the steps before the last leave.
inline constexpr int64_t kChangedFirst = 150;
inline constexpr int64_t kChangedAfter = 200;
inline constexpr int64_t kReadAt = 50;
inline constexpr int64_t kStamp = 90;
inline constexpr int64_t kModifiedAt = 70;
// The write descriptor of the open file.
inline constexpr int kRequestWriteFd = 13;
// A nanosecond field that is no time's.
inline constexpr uint32_t kNoNanoseconds = 1'000'000'000;

struct Attributes {
  uint32_t mode = 0;
  uid_t owner = 0;
  gid_t group = 0;
  uint32_t links = 0;
  uint64_t size = 0;
};

// What a read of the row says after the change.
enum class RowThen : uint64_t { kThere, kGone, kUnread };
// What a refresh does: it can read the attributes and not record them.
enum class Refresh : uint64_t { kWorks, kUnrecorded, kUnread };

struct SetattrGhost {
  // The harness's own.
  const SetattrRequest *absl_nullable request = nullptr;

  // What the backing filesystem must be told, as the request, the object and
  // the caller have it.
  bool kill_priv = false;
  bool remove_capability = false;
  bool server_checks = false;
  bool runs_a_chown = false;
  bool may_ask_for_a_chown = false;
  // The size: by the object's path, or through the write descriptor that dcfs
  // holds, or else through one opened for it.
  bool truncates_by_path = false;
  bool through_the_writers = false;

  // The world.
  Attributes before;
  // What the row has of it while its attributes are unknown.
  Attributes last_recorded;
  Attributes after;
  bool no_times = false;
  bool capability_absent = false;
  bool shown_without_cap_fowner = false;
  CapabilitySet over_the_inode;
  bool owner_may_change = false;
  // The kernel, or a dead mount's holders, may write it with no request.
  bool unseen = false;
  RowThen row_then = RowThen::kThere;
  Refresh refresh = Refresh::kWorks;
  // The read of the attributes after a syscall that failed, or, of a removed
  // object, after any, fails.
  bool stat_then_fails = false;
  // The access time was to be set beside something else, which was changed
  // before it: the ctime was then another before that step.
  bool changed_first = false;

  // What happened.
  // On NFS: the directory has the time that a program gave it, and is not to
  // get back the one from before a change of dcfs's own.
  bool kept_time_dropped = false;
  bool stamp_dropped = false;
  bool read_after = false;
  // The failure of a read for the reply as it lies in memory (raw_answer.h,
  // Inlined), if there was one.
  uintptr_t unread = 0;
};
extern SetattrGhost g_setattr __asm__("proof_setattr");

// The record of the removed object.
extern RemovedSlot g_removed_record __asm__("proof_removed_record");
// The open file's, which the harness makes.
extern void *absl_nullable g_open_record __asm__("proof_open_record");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SETATTR_GHOST_H_
