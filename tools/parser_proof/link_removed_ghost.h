// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a link of a removed object (link_removed_stubs.cc) keep for
// harness_link_removed.cc: the object's record, what is in flight, and how far
// the request is.
#ifndef TOOLS_PARSER_PROOF_LINK_REMOVED_GHOST_H_
#define TOOLS_PARSER_PROOF_LINK_REMOVED_GHOST_H_

#include <sys/types.h>

#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/open_file_slot.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

// The directory of the new name, which is not the object (kRequestInode).
inline constexpr InodeId kLinkParent = 1;
inline constexpr std::string_view kLinkName = "a";

// The size by the row that is gone. Chosen: any number that kSizeNow is not.
inline constexpr off_t kRowSize = 10;
// The size as the object is now. Chosen: any number that kRowSize is not.
inline constexpr off_t kSizeNow = 20;

struct LinkRemovedGhost {
  // The object's entry in DirCacheFS::removed_, and the file that it holds.
  RawOpenFile held = {.fd = kRequestRemovedFd};
  RemovedSlot record = {.id = kRequestInode, .row = {}, .fd = &held};
  // Of whatever fails.
  int error = 0;

  // The change of the directory and the guards of the object, in flight.
  bool directory_held = false;
  bool guards_held = false;

  // The syscall was made, made the link, and that was recorded.
  bool asked = false;
  bool linked = false;
  bool recorded = false;
  // That the row is back was noted, and then the record went.
  bool noted = false;
  bool erased = false;

  bool directory_dropped = false;
  bool object_dropped = false;
  bool answered_as_failed = false;
  bool entry_replied = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern LinkRemovedGhost g_link_removed __asm__("proof_link_removed");

class LinkRemovedKernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override;
};

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_LINK_REMOVED_GHOST_H_
