// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a read of attributes that waits
// (harness_readlink.cc, with ATTRIBUTES), beside readlink_stubs.cc: the three
// parts of the read (dcfs/backing.h), and its record. The size stands for all
// the attributes.
#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdint>
#include <optional>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/written_files.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/readlink_ghost.h"

namespace dcfs {
namespace {

int g_held_fd = kLinkFd;

bool IsHeld(const FileDescriptor *absl_nullable fd) {
  return fd != nullptr && *reinterpret_cast<const int *>(fd) == kLinkFd;
}

// What was read.
struct statx Attrs() {
  struct statx stx = {};
  stx.stx_mask = STATX_BASIC_STATS;
  stx.stx_mode = S_IFREG;
  stx.stx_nlink = 1;
  stx.stx_size = static_cast<uint64_t>(g_link.answer);
  return stx;
}

}  // namespace

absl::StatusOr<AttrsQuestion> BeginReadAttrs(
    Context &ctx, Request &request, InodeId id,
    absl::optional_ref<const FileDescriptor> held) {
  Check(id == kLink, "other-inode");
  Check(held.has_value() == g_link.held, "other-descriptor");
  Check(request.unique == kUnique, "state-of-another");
  if (LinkFails("begin-read-attrs")) return AnyDatabaseError();
  return AttrsQuestion{.id = id,
                       .snapshot = {.seq = ctx.fills.seq},
                       .held = held.as_pointer(),
                       .row = {}};
}

co::Co<absl::StatusOr<ReachedObject>> AskAttrs(Context &,
                                               const AttrsQuestion &question) {
  Check(question.id == kLink, "other-inode");
  Check(!g_link.held || IsHeld(question.held), "other-descriptor");
  g_link.half_read = true;
  absl::StatusOr<int> read =
      co_await co::Blocking([] { return LinkIsRead("ask-attrs"); });
  if (!read.ok()) co_return read.status();
  ReachedObject reached;
  reached.stx = Attrs();
  co_return reached;
}

// NOLINTBEGIN(performance-unnecessary-value-param): the product's signature
absl::StatusOr<struct statx> EndReadAttrs(
    Context &, Request &request, AttrsQuestion question,
    absl::StatusOr<ReachedObject> answer) {
  Check(question.id == kLink, "other-inode");
  Check(request.unique == kUnique, "state-of-another");
  g_link.half_read = false;
  if (!answer.ok()) return answer.status();
  if (LinkFails("end-read-attrs")) return AnyDatabaseError();
  return answer->stx;
}
// NOLINTEND(performance-unnecessary-value-param)

void NoteHeldAttrsRead(Context &, InodeId id, const struct statx &) {
  Check(id == kLink && g_link.held, "noted-as-held");
}

absl::Status FillAttrsFromStatx(Context &, InodeId id, CacheFill snapshot,
                                const struct statx &stx) {
  Check(id == kLink, "other-inode");
  Check(!g_link.held && !g_link.unseen_when_asked, "recorded-though-unseen");
  return FillLink(snapshot, static_cast<char>(stx.stx_size)).status();
}

bool MayStoreUnseen(const Context &, InodeId, mode_t) {
  g_link.unseen_when_asked = g_link.unseen;
  return g_link.unseen;
}

co::Co<absl::StatusOr<struct statx>> CoStatFd(Context &, Request &request,
                                              const FileDescriptor &fd) {
  Check(IsHeld(&fd), "other-descriptor");
  ++request.backing_calls;
  // What failed before is nothing to the answer.
  g_link.failed = false;
  absl::StatusOr<int> read =
      co_await co::Blocking([] { return LinkIsRead("stat-fd"); });
  if (!read.ok()) co_return read.status();
  co_return Attrs();
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): it is dcfs's.
absl::optional_ref<const FileDescriptor> WrittenFiles::HeldOf(
    int64_t id) const {
  Check(id == kLink, "other-inode");
  if (!g_link.held) return std::nullopt;
  return *reinterpret_cast<const FileDescriptor *>(&g_held_fd);
}

}  // namespace dcfs
