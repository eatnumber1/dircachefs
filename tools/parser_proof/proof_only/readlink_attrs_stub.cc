// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The attributes of the symlink of a READLINK (harness_readlink.cc), read as
// the same harness proves of DirCacheFS::ReadAttr, with ATTRIBUTES: it waits
// once, and one that is removed meanwhile is answered too.
#include <sys/stat.h>

#include <cerrno>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/readlink_ghost.h"

namespace dcfs {

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): it is dcfs's.
co::Co<absl::StatusOr<ReplyAttr>> DirCacheFS::ReadAttr(Request &, InodeId id,
                                                       ReplyAttr current) {
  Check(id == kLink && !current.attr.valid, "read-though-known");
  absl::StatusOr<int> read =
      co_await co::Blocking([] { return LinkFails("read-attr") ? -EIO : 0; });
  if (!read.ok()) co_return read.status();
  current.attr.st.st_mode = g_link.is_link ? S_IFLNK : S_IFREG;
  co_return current;
}

}  // namespace dcfs
