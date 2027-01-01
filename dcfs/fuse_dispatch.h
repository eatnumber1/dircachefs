// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FUSE_DISPATCH_H_
#define DCFS_FUSE_DISPATCH_H_

#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/disk_wait.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"

namespace dcfs {

// Serves each request SessionLoop hands on with the DirCacheFS method for
// it, inside one frame of the protocol events and of the runtime invariant
// checks (fuse_dispatch.cc's Serve), and answers ENOSYS to the opcodes dcfs
// does not serve, as libfuse 3.18.2 answered them for ops dcfs did not
// fill (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 1.2).
class FuseDispatch final : public RequestHandler {
 public:
  // `fs` is not owned and must outlive this.
  explicit FuseDispatch(DirCacheFS &fs) : fs_(fs) {}

  void Serve(const DecodedRequest &request, ReplySink &sink) override;
  // The periodic sync point's next step, if one is under way or due.
  bool AfterRequest() override {
    NoLockHeld().AssertMayWaitForDisk();
    Request request;  // The step's own: no request asked for it.
    return fs_.RunDueSyncPoint(request);
  }
  bool ForgetsFirst() const override { return fs_.AwaitsForgets(); }
  // DirCacheFS::Init's choice.
  absl::StatusOr<InitChoice> Init(const InitOffer &offer) override {
    return fs_.Init(offer);
  }
  // DirCacheFS::Destroy, inside the protocol events' destroy checks; none of
  // it for a poisoned cache, which main.cc records.
  void Destroy() override;

 private:
  DirCacheFS &fs_;
};

}  // namespace dcfs

#endif  // DCFS_FUSE_DISPATCH_H_
