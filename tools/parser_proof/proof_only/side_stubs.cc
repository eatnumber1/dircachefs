// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of the look at a directory's side: the row, the way up and the read
// of the attributes. Each stub is the contract of the function it is linked
// over, for the one directory of side_ghost.h: any answer that it may give,
// failures included. Those that ask the backing may wait for a disk, and
// another request runs meanwhile.
#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdint>
#include <optional>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/side_ghost.h"

namespace dcfs {

SideGhost g_side;

void CheckNoneIsMisled(const Context &ctx) {
  bool is_known = g_side.recorded || ctx.mountpoints.below.contains(kLookedAt);
  Check(
      !g_side.owed || is_known || ctx.mountpoints.unsettled.contains(kLookedAt),
      "nothing-says-it-is-unknown");
}

namespace {

// chosen: any, for the fill that the look begins.
constexpr uint64_t kSnapshot = 3;

bool Fails(const void *absl_nonnull name) {
  bool fails = Either(name);
  if (fails) g_side.failed = true;
  return fails;
}

// A wait for a disk. Another request may look at the same directory meanwhile,
// find its side, and do with that what this one would; then one may fail to.
void Waits(Context &ctx) {
  CheckNoneIsMisled(ctx);
  MountpointNames &mountpoints = ctx.mountpoints;
  if (Either("another-finds-it")) {
    if (g_side.is_below) {
      mountpoints.below.insert(kLookedAt);
    } else {
      g_side.recorded = true;
    }
    mountpoints.unsettled.erase(kLookedAt);
    g_side.owed = false;
  }
  if (Either("another-fails-to")) {
    mountpoints.unsettled.insert(kLookedAt);
    g_side.owed = true;
  }
}

}  // namespace

// The database, which no request waits for.
absl::StatusOr<std::optional<mode_t>> ModeIfNotKnownOutside(Context &,
                                                            InodeId id) {
  Check(id == kLookedAt, "mode-of-another");
  if (Fails("mode")) return AnyErrno();
  if (g_side.recorded) return std::optional<mode_t>();
  return std::optional<mode_t>(g_side.is_directory ? S_IFDIR : S_IFREG);
}
absl::StatusOr<bool> KnownOutside(Context &, InodeId id) {
  if (Fails("known")) return AnyErrno();
  if (id == kLookedAt) return g_side.recorded;
  Check(id == kRootInode || id == kTheName, "outside-of-another");
  return id == kRootInode;
}
// (Another one if the number went to another object.)
absl::StatusOr<uint32_t> GetGeneration(Context &, InodeId id) {
  Check(id == kLookedAt, "generation-of-another");
  if (Fails("generation")) return AnyErrno();
  return Fails("another-object") ? 2 : 1;
}
CacheFill BeginFill(const Context &) {
  g_side.began = true;
  g_side.read = false;
  return {.seq = kSnapshot};
}

absl::StatusOr<InodeId> ParentOf(Context &ctx, Request &, InodeId dir,
                                 std::optional<InterruptionPoint>) {
  Check(dir == kLookedAt, "parent-of-another");
  g_side.asked = true;
  Waits(ctx);
  if (Fails("parent")) return AnyErrno();
  return g_side.is_below ? kTheName : kRootInode;
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names.
// absl::StatusOr<struct statx> as it lies in memory (io_stubs.cc, RawStat).
struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx StatOfNode(Context &ctx, Request &, InodeId id) __asm__(
    "_ZN4dcfs8StatNodeERNS_7ContextERNS_7RequestEl");
RawStatx StatOfNode(Context &ctx, Request &, InodeId id) {
  Check(id == kLookedAt, "statx-of-another");
  Check(g_side.began, "snapshot-after-the-statx");
  g_side.asked = true;
  Waits(ctx);
  g_side.read = true;
  RawStatx raw = {.status = Inlined(0), .value = {}};
  raw.value.stx_ino = static_cast<uint64_t>(kLookedAt);
  if (Fails("statx")) raw.status = Inlined(AnyErrno());
  return raw;
}
// A number in an error's text, which no proof keeps.
void *absl_nonnull Number(void *absl_nonnull stream, int64_t) __asm__(
    "_ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEl");
void *absl_nonnull Number(void *absl_nonnull stream, int64_t) { return stream; }
// NOLINTEND(misc-use-internal-linkage)

// Recorded, unless the directory is taken for one below a name or a change of
// it came between (CanFill), which is no error.
absl::Status FillAttrsFromStatx(Context &ctx, InodeId id, CacheFill snapshot,
                                const struct statx &stx) {
  Check(id == kLookedAt && snapshot.seq == kSnapshot && g_side.read &&
            stx.stx_ino == static_cast<uint64_t>(kLookedAt),
        "records-another");
  Check(!g_side.is_below, "recorded-below-a-name");
  if (ctx.mountpoints.unsettled.contains(id)) return absl::OkStatus();
  if (Fails("a-change-came-between")) return absl::OkStatus();
  if (Fails("record")) return AnyErrno();
  g_side.recorded = true;
  g_side.owed = false;
  return absl::OkStatus();
}

}  // namespace dcfs
