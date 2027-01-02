// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a retry of refused deletes (retry_stubs.cc) keep for its
// harness (harness_retry_deletes.cc): the one object, its row and what other
// requests do to both.
#ifndef TOOLS_PARSER_PROOF_RETRY_GHOST_H_
#define TOOLS_PARSER_PROOF_RETRY_GHOST_H_

#include <cstdint>
#include <optional>

#include "absl/base/nullability.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/pending_deletes.h"

namespace dcfs {

// chosen: far from any number that dcfs makes up.
inline constexpr InodeId kRetried = 20;

// What comes at the first read that waits: whether it fails, and what others
// do.
struct FirstRead {
  bool fails = false;
  bool retries = false;
  bool links = false;
  bool opens = false;
};

struct RetryGhost {
  PendingDeletes *absl_nullable deletes = nullptr;
  // Whether the object has a name, and whether it is a directory, which never
  // gets one again.
  bool named = false;
  bool directory = false;
  // Whether a program has it open.
  bool open = false;
  // Whether its row is there; and whether the row of its number is its own
  // still, which it is while a descriptor holds the object.
  bool row = true;
  bool own_row = true;
  // Whether a mutation of it is in flight, and whether one began or ended since
  // the last snapshot.
  bool changing = false;
  bool changed = false;
  // The descriptors that are open, a bit for each, and the next number.
  uint32_t fds = 0;
  int next_fd = 0;
  // Whether another request did something while a read waited, and whether that
  // was the kernel's last FORGET.
  bool met_another = false;
  bool forgotten = false;
  // How many reads of the object failed, and how many of those were told.
  int unread = 0;
  int told = 0;
  // Where a run takes the cases of the first read one by one, until that read:
  // this one's.
  std::optional<FirstRead> first;
  // Whether a read of the row failed.
  bool row_unread = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern RetryGhost g_retry __asm__("proof_retry_ghost");

// PendingDeletes's private members: an explicit instantiation may name them
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct ExposeDeletes {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};
struct RetriedRefusedTag {};
constexpr auto MemberOf(RetriedRefusedTag);
template struct ExposeDeletes<RetriedRefusedTag, &PendingDeletes::refused_>;
struct RetriedUnreadTag {};
constexpr auto MemberOf(RetriedUnreadTag);
template struct ExposeDeletes<RetriedUnreadTag, &PendingDeletes::unread_>;
inline auto &RefusedOf(PendingDeletes &deletes) {
  return deletes.*MemberOf(RetriedRefusedTag());
}
inline auto &UnreadOf(PendingDeletes &deletes) {
  return deletes.*MemberOf(RetriedUnreadTag());
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_RETRY_GHOST_H_
