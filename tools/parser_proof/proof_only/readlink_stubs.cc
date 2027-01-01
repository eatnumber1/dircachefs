// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a READLINK (harness_readlink.cc): the
// statements about the link's row, the reads of the backing filesystem, and the
// guard of the fills. Each stub is the contract of the function it is linked
// over. A read that is waited for is one wait here.
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/readlink_ghost.h"

namespace dcfs {

ReadlinkGhost g_link;

// Bits, and no && or ||: a branch would double the paths of the rest of the
// run. NOLINTBEGIN(readability-implicit-bool-conversion): bools as bits, see
// above.
void CheckTheRowIsTrue() {
  Check(!g_link.recorded | (g_link.row == g_link.target), "row-of-another");
  Check(!g_link.recorded | !g_link.changing, "known-while-it-changes");
  Check(!g_link.recorded | g_link.exists, "known-without-a-row");
  Check(!g_link.recorded | !g_link.unseen, "known-though-unseen");
}
// NOLINTEND(readability-implicit-bool-conversion)

bool LinkFails(const void *absl_nonnull name) {
  if (!Either(name)) return false;
  g_link.failed = true;
  return true;
}

int LinkIsRead(const void *absl_nonnull name) {
  if (LinkFails(name)) return -EIO;
  ++g_link.reads;
  g_link.told = true;
  g_link.answer = g_link.target;
  return 0;
}

namespace {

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
  g_link.target = AnyLetter("target");
  g_link.row = AnyLetter("row");
  g_link.recorded = Either("recorded-by-others");
  g_link.changing = Either("changed-by-others");
  g_link.touched = Any64("touched");
  // Opened, so that the kernel may change it unseen, or no longer.
  g_link.unseen = Either("unseen-by-others");
  Assume(!g_link.unseen | before.unseen | before.may_be_opened);
  // Each phase 1 and each end of a change moves the guard's clock. The change's
  // system call, between the two, does not, nor does a fill of another READLINK
  // or a row that goes.
  bool untouched = g_link.touched == before.touched;
  Assume(untouched |
         ((g_link.touched > clock) & (g_link.touched <= ctx.fills.seq)));
  Assume(!untouched | ((g_link.changing == before.changing) &
                       (g_link.unseen == before.unseen) &
                       (before.changing | (g_link.target == before.target))));
  // What this proof shows of this request holds for every other.
  Assume(!g_link.recorded | ((g_link.row == g_link.target) & !g_link.changing &
                             g_link.exists & !g_link.unseen));
  g_link.overlapped = before.overlapped | !untouched;
}
// NOLINTEND(readability-implicit-bool-conversion)

void RemovedByOthers(Context &ctx) {
  g_link.removed_meanwhile = true;
  g_link.exists = false;
  g_link.recorded = false;
  g_link.touched = ++ctx.fills.seq;
  g_link.overlapped = true;
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

absl::StatusOr<CachedAttr> GetAttr(Context &, InodeId id) {
  Check(id == kLink, "other-inode");
  if (LinkFails("get-attr")) return AnyDatabaseError();
  if (!g_link.exists) return absl::Status(absl::StatusCode::kNotFound, "");
  CachedAttr attr;
  attr.st.st_mode = g_link.is_link ? S_IFLNK : S_IFREG;
  return attr;
}
absl::StatusOr<SymlinkQuestion> BeginReadSymlink(Context &, Request &request,
                                                 InodeId id) {
  Check(id == kLink && g_link.is_link, "other-inode");
  Check(request.unique == kUnique, "state-of-another");
  if (!g_link.exists) return absl::Status(absl::StatusCode::kNotFound, "");
  if (LinkFails("begin-read-symlink")) return AnyDatabaseError();
  return SymlinkQuestion{.id = id, .snapshot = {}, .row = {}};
}
co::Co<SymlinkAnswer> AskSymlink(Context &, const SymlinkQuestion &question) {
  Check(question.id == kLink, "other-inode");
  g_link.half_read = true;
  SymlinkAnswer answer = {
      .reached = absl::Status(absl::StatusCode::kUnknown, ""),
      .target = AnyErrno()};
  absl::StatusOr<int> read =
      co_await co::Blocking([] { return LinkIsRead("read-symlink"); });
  if (read.ok()) answer.target = Text(g_link.answer);
  co_return answer;
}
// NOLINTBEGIN(performance-unnecessary-value-param): the product's signature
absl::StatusOr<std::string> EndReadSymlink(Context &, Request &request,
                                           SymlinkQuestion question,
                                           SymlinkAnswer answer) {
  Check(question.id == kLink, "other-inode");
  Check(request.unique == kUnique, "state-of-another");
  g_link.half_read = false;
  if (LinkFails("end-read-symlink")) return AnyDatabaseError();
  return std::move(answer.target);
}
// NOLINTEND(performance-unnecessary-value-param)
co::Co<absl::StatusOr<std::string>> ReadSymlinkFd(Context &, Request &request,
                                                  const FileDescriptor &fd) {
  Check(*reinterpret_cast<const int *>(&fd) == kLinkFd, "other-descriptor");
  ++request.backing_calls;
  // What failed before is nothing to the answer.
  g_link.failed = false;
  absl::StatusOr<int> read =
      co_await co::Blocking([] { return LinkIsRead("read-symlink-fd"); });
  if (!read.ok()) co_return read.status();
  co_return Text(g_link.answer);
}

absl::StatusOr<bool> FillLink(CacheFill snapshot, char read) {
  if (Either("fill")) {
    g_link.not_recorded = true;
    return AnyDatabaseError();
  }
  // CanFill, which also refuses an object that is never recorded, and a
  // snapshot from before the guards were pruned.
  bool refused = Either("cannot-fill");
  // NOLINTBEGIN(readability-implicit-bool-conversion): bools as bits, see
  // above.
  // And there is nothing to record it in without a row.
  refused |= !g_link.exists;
  g_link.not_recorded |= refused;
  refused |= g_link.changing | (snapshot.seq < g_link.touched);
  // What it writes of an object that the kernel may change unseen it marks as
  // unknown (dcfs/backing.cc: WriteAttrs; harness_refresh_attrs.cc).
  refused |= g_link.unseen;
  // NOLINTEND(readability-implicit-bool-conversion)
  if (refused) return false;
  g_link.recorded = true;
  g_link.row = read;
  CheckTheRowIsTrue();
  return true;
}
absl::StatusOr<bool> FillSymlink(Context &, CacheFill snapshot, InodeId id,
                                 std::string_view target) {
  Check(id == kLink && target.size() == 1, "other-inode");
  return FillLink(snapshot, target[0]);
}
void AnswerUnrecorded(Context &, InodeId, std::string_view,
                      const absl::Status &) {}
bool Stamp(void *absl_nonnull, Request &, InodeId, int) __asm__(
    "_ZN4dcfs10DirCacheFS10StampAtimeERNS_7RequestElNS0_"
    "11SourceReadsE");
bool Stamp(void *absl_nonnull, Request &, InodeId id, int) {
  Check(id == kLink, "other-inode");
  Check(g_link.exists, "stamped-without-a-row");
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
