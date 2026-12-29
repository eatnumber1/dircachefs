// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a READLINK (harness_readlink.cc): the
// statements about the link's row, the reads of the backing filesystem, and the
// guard of the fills. Each stub is the contract of the function it is linked
// over.
#include <sys/stat.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/readlink_ghost.h"

namespace dcfs {

ReadlinkGhost g_link;

// Bits, and no && or ||: a branch would double the paths of the rest of the
// run. NOLINTBEGIN(readability-implicit-bool-conversion): bools as bits, see
// above.
void CheckTheRowIsTrue() {
  Check(!g_link.recorded | (g_link.row == g_link.target), "row-of-another");
  Check(!g_link.recorded | !g_link.changing, "known-while-it-changes");
}
// NOLINTEND(readability-implicit-bool-conversion)

namespace {

bool Fails(const void *absl_nonnull name) {
  if (!Either(name)) return false;
  g_link.failed = true;
  return true;
}

std::string Text(char letter) { return {letter}; }

}  // namespace

// (New values that are assumed to agree with the old ones, and no steps from
// them, whose terms would grow with each wait; and no branch, which would
// double the paths of the rest of the run.)
// NOLINTBEGIN(readability-implicit-bool-conversion): bools as bits, see above.
void Others(Context &ctx) {
  ReadlinkGhost before = g_link;
  uint64_t clock = ctx.fills.seq;
  uint64_t steps = Any32("steps-of-others");
  ctx.fills.seq = clock + steps;
  ctx.request.unique = Any64("unique-of-another");
  ctx.request.backing_calls = Any64("calls-of-another");
  g_link.target = AnyLetter("target");
  g_link.row = AnyLetter("row");
  g_link.recorded = Either("recorded-by-others");
  g_link.changing = Either("changed-by-others");
  g_link.touched = Any64("touched");
  // Each phase 1 and each end of a change moves the guard's clock. The change's
  // system call, between the two, does not, nor does a fill of another READLINK
  // or a row that goes.
  bool untouched = g_link.touched == before.touched;
  Assume(untouched |
         ((g_link.touched > clock) & (g_link.touched <= ctx.fills.seq)));
  Assume(!untouched | ((g_link.changing == before.changing) &
                       (before.changing | (g_link.target == before.target))));
  // What this proof shows of this request holds for every other.
  Assume(!g_link.recorded | ((g_link.row == g_link.target) & !g_link.changing));
  g_link.overlapped = before.overlapped | !untouched;
}
// NOLINTEND(readability-implicit-bool-conversion)

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

struct RawAttr {
  uintptr_t status = 0;
  ReplyAttr value;
};
absl::StatusOr<CachedAttr> GetAttr(Context &, InodeId id) {
  Check(id == kLink, "other-inode");
  if (Fails("get-attr")) return AnyDatabaseError();
  if (!g_link.exists) return absl::Status(absl::StatusCode::kNotFound, "");
  return CachedAttr{};
}
using Point = std::optional<InterruptionPoint>;
RawAttr FreshOf(void *absl_nonnull, InodeId, const ReplyAttr &, Point) __asm__(
    "_ZN4dcfs10DirCacheFS9FreshAttrElNS_9ReplyAttrENSt3__18optionalINS_17"
    "InterruptionPointEEE");
RawAttr FreshOf(void *absl_nonnull, InodeId, const ReplyAttr &, Point) {
  RawAttr raw = {.status = Inlined(0), .value = {}};
  raw.value.attr.st.st_mode = g_link.is_link ? S_IFLNK : S_IFREG;
  if (Fails("fresh-attr")) raw.status = Inlined(AnyErrno());
  return raw;
}

absl::StatusOr<SymlinkQuestion> BeginReadSymlink(Context &ctx, InodeId id) {
  Check(id == kLink && g_link.is_link, "other-inode");
  Check(ctx.request.unique == kUnique, "state-of-another");
  if (Fails("begin-read-symlink")) return AnyDatabaseError();
  return SymlinkQuestion{.id = id, .snapshot = {}, .row = {}};
}
SymlinkAnswer AskSymlink(MountFds &, const SymlinkQuestion &question) {
  Check(question.id == kLink, "other-inode");
  if (Fails("read-symlink")) {
    return {.reached = absl::Status(absl::StatusCode::kUnknown, ""),
            .target = AnyErrno()};
  }
  ++g_link.reads;
  g_link.told = true;
  g_link.answer = g_link.target;
  return {.reached = absl::Status(absl::StatusCode::kUnknown, ""),
          .target = Text(g_link.target)};
}
// NOLINTBEGIN(performance-unnecessary-value-param): the product's signature
absl::StatusOr<std::string> EndReadSymlink(Context &ctx,
                                           SymlinkQuestion question,
                                           SymlinkAnswer answer) {
  Check(question.id == kLink, "other-inode");
  Check(ctx.request.unique == kUnique, "state-of-another");
  if (Fails("end-read-symlink")) return AnyDatabaseError();
  return std::move(answer.target);
}
// NOLINTEND(performance-unnecessary-value-param)
absl::StatusOr<std::string> ReadSymlinkFd(const FileDescriptor &fd) {
  Check(*reinterpret_cast<const int *>(&fd) == kLinkFd, "other-descriptor");
  if (Fails("read-symlink-fd")) return AnyErrno();
  ++g_link.reads;
  g_link.told = true;
  g_link.answer = g_link.target;
  return Text(g_link.target);
}

absl::StatusOr<bool> FillSymlink(Context &, FillSnapshot snapshot, InodeId id,
                                 std::string_view target) {
  Check(id == kLink && target.size() == 1, "other-inode");
  if (Either("fill-symlink")) {
    g_link.not_recorded = true;
    return AnyDatabaseError();
  }
  // CanFill, which also refuses an object that is never recorded, and a
  // snapshot from before the guards were pruned.
  bool refused = Either("cannot-fill");
  // NOLINTBEGIN(readability-implicit-bool-conversion): bools as bits, see
  // above.
  g_link.not_recorded |= refused;
  refused |= g_link.changing | (snapshot.seq < g_link.touched);
  // NOLINTEND(readability-implicit-bool-conversion)
  if (refused) return false;
  g_link.recorded = true;
  g_link.row = target[0];
  CheckTheRowIsTrue();
  return true;
}
void AnswerUnrecorded(Context &, InodeId, std::string_view,
                      const absl::Status &) {}
bool Stamp(void *absl_nonnull, InodeId,
           int) __asm__("_ZN4dcfs10DirCacheFS10StampAtimeElNS0_11SourceReadsE");
bool Stamp(void *absl_nonnull, InodeId id, int) {
  Check(id == kLink, "other-inode");
  ++g_link.stamps;
  return true;
}

// Its argument stops owning the number (bedrock/syscalls.h).
absl::Status CloseFd(int &fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseFd(int &fd) {
  fd = -1;
  return absl::OkStatus();
}

// A static of a function, made once: there is one thread.
int GuardAcquireOnce(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquireOnce(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardReleaseOnce(uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_release");
void GuardReleaseOnce(uint8_t *absl_nonnull guard) { *guard = 1; }
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
