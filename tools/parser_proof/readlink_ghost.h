// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a READLINK (readlink_stubs.cc) keep for its harness: the
// target of the one symlink, as the backing filesystem has it and as the
// cache's row says, and what other requests do to it meanwhile. For a read of
// attributes (ATTRIBUTES), the target is they, and for one of the filesystem's
// size (FILESYSTEM), it.
#ifndef TOOLS_PARSER_PROOF_READLINK_GHOST_H_
#define TOOLS_PARSER_PROOF_READLINK_GHOST_H_

#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// The symlink's nodeid. Concrete: crux cannot follow a table's hash of any id.
inline constexpr int64_t kLink = 7;

// The descriptor that dcfs keeps of it once it is removed.
inline constexpr int kLinkFd = 3;

// The number of the request (Request::unique).
inline constexpr uint64_t kUnique = 5;

struct ReadlinkGhost {
  // The target now, by its one letter, and what the row says it is, if it does.
  char target = 'a';
  bool recorded = false;
  char row = 'a';
  // Whether there is a row, and whether its object is a symlink.
  bool exists = true;
  bool is_link = true;
  // Whether another request removed it since this one began: its row is gone
  // then (`exists` is false), and dcfs holds a descriptor of it. And whether
  // the scope of the request is cancelled.
  bool removed_meanwhile = false;
  bool cancelled = false;
  // Whether dcfs holds a descriptor of it meanwhile, and whether the kernel may
  // change it unseen.
  bool held = false;
  bool unseen = false;
  // Whether it was so when this request asked, which it must before it records
  // anything, and whether others may open it.
  bool unseen_when_asked = true;
  bool may_be_opened = false;
  // Whether a change of another request is between its phase 1 and its end, and
  // the guard's clock at the last of either (FillGuards::touched).
  bool changing = false;
  uint64_t touched = 0;
  // Whether another request changed it since this one began, or was at it then.
  bool overlapped = false;

  // What this request was told last by the backing filesystem.
  bool told = false;
  char answer = 'a';
  int reads = 0;
  // Whether the second part of a read was made and the third has not followed.
  // It must, also where the second failed: it says what that means for the row.
  bool half_read = false;
  // Whether what the request waits for is being done.
  bool in_wait = false;
  int stamps = 0;
  // Whether a call or a statement failed, and whether the record did or was
  // refused for what no other request did.
  bool failed = false;
  bool not_recorded = false;
  // With FILESYSTEM, the errno of what failed.
  int error = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern ReadlinkGhost g_link __asm__("proof_readlink_ghost");

// What other requests may do between two steps of this one: change the link, to
// the end or not, and end a change.
void Others(Context &ctx);
// The part of it that is a removal of the link: what it does to the ghost.
void RemovedByOthers(Context &ctx);
[[clang::always_inline]] inline char AnyLetter(const void *absl_nonnull name) {
  constexpr uint32_t kLast = 'z' - 'a';
  return static_cast<char>('a' + Any32UpTo(name, kLast));
}
// What a stop may find at any moment.
void CheckTheRowIsTrue();
// Whether the call or statement `name` fails, which is any answer.
bool LinkFails(const void *absl_nonnull name);
// What a read of the link that is waited for does, when it does not fail: 0, or
// it is negative.
int LinkIsRead(const void *absl_nonnull name);
// A record of `read`, what was read since `snapshot`: whether it was made.
absl::StatusOr<bool> FillLink(CacheFill snapshot, char read);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_READLINK_GHOST_H_
