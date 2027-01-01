// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/pending_deletes.h"

#include <linux/stat.h>
#include <sys/stat.h>

#include <optional>
#include <utility>

#include "absl/base/thread_annotations.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/source_location.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sorted_keys.h"

namespace dcfs {
namespace {

// The statx of the object that `held` holds, told to the invariant checks
// first, as each call that takes only a descriptor is; as its caller's, so that
// a sweep of failures tells the callers apart.
absl::StatusOr<struct statx> StatHeld(
    Context &ctx, Request &request, const FileDescriptor &held,
    absl::SourceLocation site = absl::SourceLocation::current())
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ctx.NoteBackingCall(request, "StatFd");
  ctx.events->BackingCall(ctx, "StatFd", site);
  return StatFd(ctx, request, held);
}

}  // namespace

void PendingDeletes::NoteRefused(InodeId id,
                                 std::optional<FileDescriptor> held) {
  Refused refused{.held = std::move(held)};
  if (absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id); row.ok()) {
    refused.fuse_gen = row->fuse_gen;
  }
  refused_.insert_or_assign(id, std::move(refused));
}

void PendingDeletes::NoteUnread(InodeId id, FileDescriptor held) {
  unread_.insert_or_assign(id, std::move(held));
}

void PendingDeletes::Drop(InodeId id) { refused_.erase(id); }

void PendingDeletes::Forgotten(InodeId id) {
  if (auto refused = refused_.find(id); refused != refused_.end()) {
    refused->second.held.reset();
  }
  unread_.erase(id);
}

bool PendingDeletes::IsRowOf(InodeId id, const Refused &refused) {
  // (The object it holds has its inode number still.)
  if (refused.held.has_value()) return true;
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  // One that cannot be read is tried, and refused again.
  return !row.ok() || std::cmp_equal(row->fuse_gen, refused.fuse_gen);
}

void PendingDeletes::Retry(
    Request &request, absl::FunctionRef<bool(InodeId)> is_open,
    absl::FunctionRef<absl::Status(InodeId, std::optional<FileDescriptor> &)>
        retire) {
  for (InodeId id : SortedKeys(unread_)) {
    auto unread = unread_.find(id);
    // (Of an open one the last release sees to the row.)
    if (!is_open(id)) {
      absl::StatusOr<struct statx> stx =
          StatHeld(ctx_, request, unread->second);
      if (!stx.ok()) {
        LogPhase3Failure("the retry of a removal", stx.status());
        continue;
      }
      if (stx->stx_nlink == 0) NoteRefused(id, std::move(unread->second));
    }
    unread_.erase(unread);
  }
  for (InodeId id : SortedKeys(refused_)) RetryRefused(request, id, retire);
}

void PendingDeletes::RetryRefused(
    Request &request, InodeId id,
    absl::FunctionRef<absl::Status(InodeId, std::optional<FileDescriptor> &)>
        retire) {
  Refused &refused = refused_.at(id);
  if (!IsRowOf(id, refused)) {
    refused_.erase(id);
    return;
  }
  if (refused.held.has_value()) {
    absl::StatusOr<struct statx> stx = StatHeld(ctx_, request, *refused.held);
    if (!stx.ok()) {
      LogPhase3Failure("the retry of a refused delete", stx.status());
      return;
    }
    // Linked since, behind dcfs. (A directory cannot be, and its count may not
    // be 0 on every filesystem.)
    if (!S_ISDIR(stx->stx_mode) && stx->stx_nlink != 0) {
      refused_.erase(id);
      return;
    }
  }
  if (absl::Status retired = retire(id, refused.held); !retired.ok()) {
    LOG(WARNING) << "could not delete the row of removed inode " << id
                 << " (tried again at the next removal and at the stop): "
                 << retired;
  }
}

}  // namespace dcfs
