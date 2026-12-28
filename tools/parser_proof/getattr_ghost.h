// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a whole GETATTR (getattr_stubs.cc) keep for
// its harness: what the object has, what the cache's row says of it, which call
// fails, and what happened.
#ifndef TOOLS_PARSER_PROOF_GETATTR_GHOST_H_
#define TOOLS_PARSER_PROOF_GETATTR_GHOST_H_

#include <sys/stat.h>
#include <sys/types.h>

#include <cstdint>

namespace dcfs {

// The descriptor of a file that was written and is closed, which dcfs holds
// until its last FORGET.
inline constexpr int kGetattrHeldFd = 13;

// How the attributes may be read from the backing filesystem.
enum class ReadBy : uint64_t {
  kNothing,
  kOpenFd,
  kHeldFd,
  kRemovedFd,
  // By handle, with nothing recorded, and with the row filled.
  kHandle,
  kFill,
};

// The calls that can fail, each at most once in a request.
enum class GetattrStep : uint64_t {
  kNone,
  kNoRow,
  kRow,
  kRead,
  // The attributes are read, but not recorded.
  kRecord,
  // The row is looked at again once they are read.
  kRowGoneMeanwhile,
  kRowMeanwhile,
  kStub,
  // Whether the object is outside every mountpoint: it is answered all the
  // same.
  kOutside,
  kReply,
};

// A time as a statx says it. (Words, so that nothing is padding.)
struct GhostTime {
  int64_t seconds = 0;
  int64_t nanoseconds = 0;
};

struct GhostAttrs {
  uint64_t mode = 0;
  nlink_t links = 0;
  uint64_t owner = 0;
  uint64_t group = 0;
  off_t size = 0;
  blkcnt_t blocks = 0;
  blksize_t block_size = 0;
  uint64_t major = 0;
  uint64_t minor = 0;
  GhostTime atime;
  GhostTime mtime;
  GhostTime ctime;
};

struct GetattrGhost {
  // The world: the call that fails, and its errno; whether the row's attributes
  // are known; what it says and what the object has now; its number; what dcfs
  // holds of the object; and what may change it unseen, or show another owner.
  GetattrStep failing = GetattrStep::kNone;
  int error = 0;
  bool known = false;
  GhostAttrs row;
  GhostAttrs now;
  uint64_t number = 0;
  bool open = false;
  bool held = false;
  bool removed = false;
  bool stored_unseen = false;
  bool suspect = false;
  bool owner_may_differ = false;
  bool outside = false;
  bool unnamed_rows = false;
  // Whether a line may come now (MayWarnUncached).
  bool may_warn = false;

  // What happened: by what the attributes were read, how often, and whether a
  // failed record was noted; and what the reply said.
  ReadBy read_by = ReadBy::kNothing;
  int reads = 0;
  bool noted = false;
  int replies = 0;
  struct stat told = {};
  bool told_for_no_time = false;
  bool told_for_ever = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern GetattrGhost g_getattr __asm__("proof_getattr");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_GETATTR_GHOST_H_
