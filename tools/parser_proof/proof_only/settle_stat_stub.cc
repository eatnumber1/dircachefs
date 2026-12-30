// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a statx says without dcfs's own hidden names (dcfs/backing.cc:
// SettleStat), for harness_refresh_attrs.cc on NFS: fewer links, or a time that
// was given back, before which the row was marked unknown.
// harness_hidden_step.cc proves it.
#include <linux/stat.h>

#include <cstdint>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "tools/parser_proof/cache_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

absl::StatusOr<struct statx> SettleStat(Context &, Request &,
                                        const FileDescriptor &,
                                        struct statx stx) {
  Check(IsTheStatx(stx), "settled-another");
  Check(g_cache.has_snapshot, "settled-before-the-snapshot");
  Check(g_cache.transactions == 0, "disk-in-a-transaction");
  if (Either("made-unknown")) g_cache.row.known = false;
  if (Either("settle")) return AnyErrno();
  uint32_t hidden = Any32("hidden-links");
  Assume(hidden <= stx.stx_nlink);
  stx.stx_nlink -= hidden;
  stx.stx_mtime.tv_sec = static_cast<int64_t>(Any64("kept-mtime"));
  // From here on this is what the statx says.
  g_cache.stx = stx;
  g_cache.settled = true;
  return stx;
}

}  // namespace dcfs
