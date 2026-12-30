// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls that read an object or sync it
// (read_calls_stubs.cc) keep for the harness of the functions that make them.
#ifndef TOOLS_PARSER_PROOF_READ_CALLS_GHOST_H_
#define TOOLS_PARSER_PROOF_READ_CALLS_GHOST_H_

#include <cstdint>

#include "absl/base/nullability.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {

// Any object but the root (FUSE_ROOT_ID, 1).
inline constexpr InodeId kReadInode = 7;
// The number of the request (RequestState::unique).
inline constexpr uint64_t kReadUnique = 5;
// The type of its handle.
inline constexpr int kReadHandleType = 1;

// The descriptors: the one that is given, one that is opened by the object's
// nodeid or again from the one that is given, one that moves no access time,
// and the source's mounts, of which the second moves none.
enum class ReadFd : int {
  kGiven = 11,
  kOpened = 12,
  kQuiet = 13,
  kMount = 14,
  kQuietMount = 15
};

struct ReadCallsGhost {
  // Whether the object is asked for by its nodeid, not by a descriptor on it.
  bool by_nodeid = false;
  // Whether its statx is to be of all the attributes that the cache stores.
  bool every_attribute = false;
  // What is asked: fdatasync(2) rather than fsync(2), or a symlink's target and
  // the size that its statx says.
  bool datasync = false;
  ShortBytes target;
  uint64_t size = 0;

  // The request, whose state another may have during a call that is waited for.
  RequestState *absl_nullable request = nullptr;

  // The calls made, and the errno that one of them ended with.
  int calls = 0;
  int error = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern ReadCallsGhost g_calls __asm__("proof_read_calls");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_READ_CALLS_GHOST_H_
