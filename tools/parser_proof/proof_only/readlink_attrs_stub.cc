// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The attributes of the symlink of a READLINK (harness_readlink.cc), read as
// the same harness proves of DirCacheFS::ReadAttr, with ATTRIBUTES. It does not
// wait here, which only costs paths: ReadTarget has read nothing before it that
// it uses after, and others may have done to the link before it began whatever
// they may do in that wait. Context::request is kept over that.
#include <sys/stat.h>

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
  if (LinkFails("read-attr")) co_return AnyErrno();
  current.attr.st.st_mode = g_link.is_link ? S_IFLNK : S_IFREG;
  co_return current;
}

}  // namespace dcfs
