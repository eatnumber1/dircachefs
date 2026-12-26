// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef FUSEWIRE_INIT_CHOICE_H_
#define FUSEWIRE_INIT_CHOICE_H_

#include <cstddef>
#include <cstdint>

#include "fusewire/fuse_wire.h"

namespace dcfs {

// The most pages a write may span, which a file system may grant when the
// kernel offers FUSE_MAX_PAGES: libfuse's FUSE_DEFAULT_MAX_PAGES_LIMIT
// (lib/fuse_i.h, libfuse 3.18.2), so max_write is this many pages.
inline constexpr uint16_t kMaxWritePages = 256;

// The oldest protocol served: Linux 6.12's, 7.41, the oldest kernel
// tested, which russ ruled the minimum (2026-10-18;
// docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 3). A policy,
// not a layout need: no request struct the decoder reads changed size
// from 7.33 on (the note's section 5). SessionLoop refuses an INIT below
// it.
inline constexpr uint32_t kMinimumProtocolMinor = 41;

// A buffer every request fits in after an INIT reply of max_write at most
// kMaxWritePages pages of `page_size` bytes (which SessionLoop checks at
// INIT), and libfuse's
// FUSE_BUFFER_HEADER_SIZE of 4096 bytes beyond (lib/fuse_i.h: its read
// buffer, so dcfs's reads ask for what libfuse's did). The kernel needs at
// least fuse_in_header, fuse_write_in and max_write
// (fs/fuse/dev.c:fuse_dev_do_read, Linux v7.3-rc7), 80 bytes beyond.
// Pinned: FuseReplyFactsTest.ABufferBelowTheLargestWriteIsEinval
constexpr size_t ReadBufferSize(size_t page_size) {
  constexpr size_t kBeyondMaxWrite = 4096;
  return (kMaxWritePages * page_size) + kBeyondMaxWrite;
}

// What a file system answers an INIT (RequestHandler::Init): the flags it
// grants, of those offered, and the limits it names.
struct InitChoice {
  InitGrants grants;
  InitLimits limits;
};

}  // namespace dcfs

#endif  // FUSEWIRE_INIT_CHOICE_H_
