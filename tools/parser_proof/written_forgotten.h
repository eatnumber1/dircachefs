// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What is right after DirCacheFS::ReconcileWritten of a written file: the check
// of its two callers' proofs, the last FORGET (harness_forget.cc) and the stop
// (harness_written_stop.cc).

#ifndef TOOLS_PARSER_PROOF_WRITTEN_FORGOTTEN_H_
#define TOOLS_PARSER_PROOF_WRITTEN_FORGOTTEN_H_

#include <linux/stat.h>

#include "absl/types/optional_ref.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/written_files.h"
#include "tools/parser_proof/forget_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {

inline bool SameTime(const struct statx_timestamp &a,
                     const struct statx_timestamp &b) {
  return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}
inline bool SameFields(const WrittenFiles::StoreFields &was,
                       const struct statx &now) {
  return was.mode == now.stx_mode && was.size == now.stx_size &&
         was.blocks == now.stx_blocks && SameTime(was.atime, now.stx_atime) &&
         SameTime(was.mtime, now.stx_mtime) &&
         SameTime(was.ctime, now.stx_ctime);
}

// `held_open`: whether its entry held a descriptor. `released`: what its last
// release found.
inline void CheckWrittenForgotten(
    DirCacheFS &fs, const Before &before, bool held_open,
    absl::optional_ref<const WrittenFiles::StoreFields> released) {
  bool stays = Written(fs).Contains(kId);
  Check(!stays || g_open.failed, "written-left");
  Check(g_forget.guard_advanced, "guard-not-advanced");
  if (!before.exists) return;
  if (g_forget.deleted) {
    Check(!stays, "deleted-yet-written");
    return;
  }
  Check(g_open.exists, "row-lost");
  Check(g_open.held == stays, "hold-as-the-entry");
  if (stays) {
    Check(!g_open.recorded.store && !g_open.recorded.attrs, "half-a-record");
    return;
  }
  Check(!g_open.recorded.attrs || held_open, "recorded-unread");
  Check(g_open.recorded.store ||
            (released.has_value() && g_open.recorded.attrs &&
             SameFields(*released, g_open.stx) && g_forget.no_capability),
        "store-not-marked");
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_WRITTEN_FORGOTTEN_H_
