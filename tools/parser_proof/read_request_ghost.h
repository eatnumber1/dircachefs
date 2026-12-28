// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a whole READLINK, STATFS, OPENDIR or FSYNCDIR
// (read_request_stubs.cc) keep for its harness, beside what those of a GETXATTR
// have (xattr_read_ghost.h, xattr_request_ghost.h): what the object has, what
// the cache knows of it, which call fails, and what happened.
#ifndef TOOLS_PARSER_PROOF_READ_REQUEST_GHOST_H_
#define TOOLS_PARSER_PROOF_READ_REQUEST_GHOST_H_

#include <cstdint>

#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {

// The calls that can fail, each beside those of Step and ReadStep.
enum class OwnStep : uint64_t {
  kNone,
  kStatFilesystem,
  // The attributes, where the cache does not have them.
  kReadAttributes,
  kKnownTarget,
  kReadTarget,
  kRecordTarget,
  kSync,
  kMakeDurable,
};

// How far the write errors of the directory were told when it was opened.
inline constexpr uint64_t kSeenWriteErrors = 5;

struct ReadRequestGhost {
  // The world: the call that fails; the symlink's target, and whether the cache
  // knows it; the filesystem's size; what the FSYNCDIR asks for, whether its
  // filesystem tells of a failed write once, and the errno of an earlier failed
  // write that this open of the directory was not told of (0: none).
  OwnStep failing = OwnStep::kNone;
  StoredXattr target;
  bool target_known = false;
  uint64_t blocks = 0;
  bool datasync = false;
  bool tells_once = false;
  int untold = 0;

  // What happened: how often the access time was stamped, the directory synced,
  // its row marked and the cache made durable; whether the target was handed to
  // be recorded; and whether the reply carried the target or the filesystem's
  // size, or an open directory, and by which handle.
  int stamps = 0;
  int syncs = 0;
  int marks = 0;
  int durables = 0;
  bool recorded = false;
  // Whether attributes that were unknown are known since.
  bool attributes_filled = false;
  bool told_target = false;
  bool told_size = false;
  bool opened = false;
  uint64_t handle = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern ReadRequestGhost g_own __asm__("proof_read_request");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_READ_REQUEST_GHOST_H_
