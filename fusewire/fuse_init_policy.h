// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs answers a FUSE_INIT: the flags it grants and the limits it
// names, for the reply //fusewire:fuse_wire encodes and SessionLoop sends. It
// is the reply libfuse sent for dcfs
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 1.3):
// DirCacheFS's choices joined with libfuse 3.18.2's defaults (history: the
// bytes were once held to libfuse's, which has left the build).
#ifndef FUSEWIRE_FUSE_INIT_POLICY_H_
#define FUSEWIRE_FUSE_INIT_POLICY_H_

#include <cstddef>
#include <cstdint>

#include "absl/status/statusor.h"
#include "fusewire/fuse_wire.h"

namespace dcfs {

// The most pages a write may span, which ChooseInit grants when the kernel
// offers FUSE_MAX_PAGES: libfuse's FUSE_DEFAULT_MAX_PAGES_LIMIT
// (lib/fuse_i.h, libfuse 3.18.2), so max_write is this many pages.
inline constexpr uint16_t kMaxWritePages = 256;

// The oldest protocol dcfs serves: Linux 6.12's, 7.41, the oldest kernel
// tested, which russ ruled the minimum (2026-10-18;
// docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 3). A policy,
// not a layout need: no request struct the decoder reads changed size
// from 7.33 on (the note's section 5). SessionLoop refuses an INIT below
// it.
inline constexpr uint32_t kMinimumProtocolMinor = 41;

// A buffer every request fits in after an INIT reply of max_write at most
// kMaxWritePages pages of `page_size` bytes (ChooseInit's largest, which
// SessionLoop checks at INIT), and libfuse's
// FUSE_BUFFER_HEADER_SIZE of 4096 bytes beyond (lib/fuse_i.h: its read
// buffer, so dcfs's reads ask for what libfuse's did). The kernel needs at
// least fuse_in_header, fuse_write_in and max_write
// (fs/fuse/dev.c:fuse_dev_do_read, Linux v7.3-rc7), 80 bytes beyond.
constexpr size_t ReadBufferSize(size_t page_size) {
  constexpr size_t kBeyondMaxWrite = 4096;
  return (kMaxWritePages * page_size) + kBeyondMaxWrite;
}

struct InitChoice {
  InitGrants grants;
  InitLimits limits;
};

// Who answers a program's second read of a symlink.
enum class SymlinkRereads {
  kKernel,  // the kernel, with the target it kept (FUSE_CACHE_SYMLINKS)
  kDcfs,    // dcfs: a read may move the symlink's access time
};

// The reply to `offer`, for a backing whose stack depth dcfs declares as
// `max_backing_stack_depth`, on pages of `page_size` bytes.
// FailedPrecondition, naming it, when the offer lacks a flag dcfs requires
// (POSIX_ACL, DONT_MASK, HANDLE_KILLPRIV_V2: DirCacheFS::Init says why).
absl::StatusOr<InitChoice> ChooseInit(const InitOffer &offer,
                                      uint32_t max_backing_stack_depth,
                                      uint32_t page_size,
                                      SymlinkRereads symlink_rereads);

}  // namespace dcfs

#endif  // FUSEWIRE_FUSE_INIT_POLICY_H_
