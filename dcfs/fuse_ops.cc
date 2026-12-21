// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fuse_ops.h"

#include <bit>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "dcfs/dir_cache_fs.h"
#include "fuse_lowlevel.h"

namespace dcfs {
namespace {

// `userdata` is the DirCacheFS main.cc gave fuse_session_new, `conn` libfuse's
// own (do_init).
void Init(void *userdata, fuse_conn_info *conn) {
  absl::Status s = static_cast<DirCacheFS *>(userdata)->Init(*conn);
  if (s.ok()) return;
  LOG(ERROR) << s;
  // libfuse gives init() no way to fail the INIT. A wanted flag not in
  // capable_ext is what it refuses (do_init's want_flags_valid): EPROTO to
  // the kernel, the session ended, and SessionLoop::Run returns an EPROTO
  // status.
  // This is the only place dcfs refuses an INIT. capable_ext is libfuse's
  // translation of the kernel's flags into the FUSE_CAP_* bits it defines,
  // the highest of which libfuse 3.18.2 defines is bit 31, so whatever the
  // kernel offers the highest unoffered bit is bit 63: there is always one
  // to want (InitOfferingEveryFlagIsStillRefused offers every kernel flag).
  conn->want_ext |= std::bit_floor(~conn->capable_ext);
}

}  // namespace

fuse_lowlevel_ops MakeFuseOps() {
  fuse_lowlevel_ops ops = {};
  ops.init = Init;
  return ops;
}

}  // namespace dcfs
