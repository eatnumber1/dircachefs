// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the cache's records of xattrs (xattr_record_stubs.cc) keep
// for the harnesses of the reads that fill them and of phase 3: whether a fill
// may record, and what was recorded.
#ifndef TOOLS_PARSER_PROOF_XATTR_RECORD_GHOST_H_
#define TOOLS_PARSER_PROOF_XATTR_RECORD_GHOST_H_

#include <array>
#include <cstddef>

#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {

// What became of a record: made, refused (another mutation of the inode, or a
// mountpoint name above it), or failed.
enum class Recording { kMade, kRefused, kFailed };

struct XattrRecord {
  // What the cache does.
  Recording fill = Recording::kMade;
  bool owns = false;
  bool may_record_capability = false;
  // Whether the whole set is recorded, or that cannot be told.
  bool whole = false;
  bool whole_fails = false;

  // What was asked of it: how often to record, and, where it was recorded, what
  // the names now have (one that is `gone` is recorded as absent).
  int asked = 0;
  bool made = false;
  std::array<StoredXattr, kMostXattrs> recorded = {};
  size_t count = 0;
  // Whether a failed record was told of (AnswerUnrecorded).
  bool told = false;
};
extern XattrRecord g_xattr_record __asm__("proof_xattr_record");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_XATTR_RECORD_GHOST_H_
