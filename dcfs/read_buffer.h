// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Lent by fusewire: step 7 deletes this file. Build nothing new on it.
// The room that SessionLoop reads a request into.
#ifndef DCFS_READ_BUFFER_H_
#define DCFS_READ_BUFFER_H_

#include <cstddef>
#include <cstdint>

#include "fusewire/init_choice.h"

namespace dcfs {

// The oldest protocol served: Linux 6.12's, 7.41.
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
  // libfuse's FUSE_BUFFER_HEADER_SIZE, as above.
  constexpr size_t kBeyondMaxWrite = 4096;
  return (kMaxWritePages * page_size) + kBeyondMaxWrite;
}

}  // namespace dcfs

#endif  // DCFS_READ_BUFFER_H_
