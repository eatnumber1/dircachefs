// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An object opened by its row (dcfs/backing.cc: OpenNode and OpenNodeToServe,
// as they are, with OpenOnce, Reach, StatOpened, FindByName, ReachByName,
// VerifyBackingIdentity, IsBareEstale, GoneWithItsName, CheckNameHoldsAnother,
// ForgetIfGone, ForgetGone and ForgetStale), for crux-llvm, over the stubs of
// the cache's rows and names, the handles and the backing filesystem's calls
// (identity_stubs.cc, which says what is taken for true of that).
//
// Proved for a file or directory in up to three directories, one in the other,
// for any inode numbers, generations and birth times, whichever of the objects
// are there, and whatever fails:
// - a descriptor is of the object of the row, or of one that has the same
//   handle, inode number, generation and birth time as far as each is told;
// - a row goes only if its object is gone, a directory's on the way up too;
// - ESTALE is said of no object that is there and that the cache has a name of;
// - after an ESTALE that is no doubt (MayBeGone) the row is gone, and after one
//   that is, or an EIO like it, the attributes are unknown;
// - the names on the way up are asked for after a bare ESTALE alone;
// - what the row says is compared with what was read after the fill's snapshot.
//
// A run is for one number of levels that answer a bare ESTALE (STALE_LEVELS),
// and for whether the next one is found to be replaced (REPLACED); BY_NAME is
// for a source where dcfs opens by the name first. The runs are all cases
// together.
//
// Not covered: a way up of more directories (each is a turn of the same loop),
// or one that comes back to where it was; OpenBy::kHandleQuietly; that the
// opens have the caller's flags; the reads of a generation, a birth time and a
// handle (ReadGeneration, KnownBtime, FileHandle); ReconcileAttrs; names that
// lead elsewhere than the cache has them, by a change that dcfs did not make;
// descriptors left open.

#include <asm-generic/errno.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "tools/parser_proof/identity_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"

namespace dcfs {
namespace {

template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

class Events final : public ProtocolEvents {
 public:
  // An object that is reached did not answer ESTALE (Identities::stale), and
  // where another is reached and found out, the run is the one for that
  // (Identities::replaced). One that dcfs takes for another though it is not
  // goes on here.
  void IdentityResolved(Context &, Ino id,
                        const IdentityCheck &check) override {
    if (check.outcome == IdentityCheck::Outcome::kStaleHandle) return;
    for (size_t level = 0; level < kLevels; ++level) {
      if (id != kIds[kWayUp[level]]) continue;
      Assume(level >= g_identities.stale);
      if (level != g_identities.stale) continue;
      const Level &of = g_identities.levels[level];
      bool another = ReachesAnother(level) && ToldApart(of.row, of.another);
      bool found = check.outcome == IdentityCheck::Outcome::kMismatch;
      Assume(g_identities.replaced ? found : !(found && another));
    }
  }
};

constexpr uint32_t kNanosecondsPerSecond = 1'000'000'000;

Identity AnyIdentity() {
  Identity is = {.ino = Any64("ino"),
                 .gen = Any32("gen"),
                 .btime_known = Either("btime-known"),
                 .btime_seconds = static_cast<int64_t>(Any64("btime-seconds")),
                 .btime_nanoseconds = Any32("btime-nanoseconds")};
  Assume(is.btime_nanoseconds < kNanosecondsPerSecond);
  return is;
}

// Any objects and any rows of them.
void AnyWayUp() {
  g_identities.stale = STALE_LEVELS;
#ifdef REPLACED
  g_identities.replaced = true;
#endif
  bool above_is_there = true;
  for (size_t at = kLevels; at > 0; --at) {
    size_t level = at - 1;
    Level &of = g_identities.levels[level];
    of.row = AnyIdentity();
    of.another = AnyIdentity();
    of.reissued = Either("reissued");
    of.named = at < g_identities.stale || Either("named");
    g_names.db.rows[kWayUp[level]].known = Either("known");
    bool there = Either("there");
    // Where the cache has its name, a directory that is gone held nothing.
    Assume(!there || !of.named || above_is_there);
    if (g_identities.replaced && level == g_identities.stale) {
      Assume(!there && of.reissued && ToldApart(of.row, of.another));
    }
    g_names.objects[kWayUp[level]].links = there ? 1 : 0;
    above_is_there = there;
  }
}

void CheckOpened(const FileDescriptor &fd) {
  const Level &of = g_identities.levels[0];
  Check(NumberOf(fd) == DescriptorOf(0, Reaches::kByHandle),
        "descriptor-of-something-else");
  Check(!ReachesAnother(0) || !ToldApart(of.row, of.another),
        "descriptor-of-another");
  Check(g_names.db.rows[kSource].present, "descriptor-without-a-row");
}

// `named`: whether the cache had a name of it.
void CheckRefused(const absl::Status &refused, bool named) {
  const Row &row = g_names.db.rows[kSource];
  absl::StatusOr<int> error = GetErrnoFromStatus(refused);
  bool stale = error.ok() && *error == ESTALE;
  // ESTALE is said of what is gone, or of what no name leads to.
  Check(!stale || !IsThere(0) || !named, "estale-of-what-is-there");
  if (stale && !g_identities.said_may_be_gone) {
    Check(!row.present, "row-of-what-is-gone-left");
  }
  if (g_identities.said_may_be_gone && !g_identities.failed) {
    Check(row.present && !row.known, "known-though-undecided");
  }
}

void Prove() {
  AnyWayUp();
  bool named = g_identities.levels[0].named;

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  Events events;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.events = &events;
  ctx.value.first_backing_call = "first";
#ifdef BY_NAME
  g_identities.by_name = true;
  ctx.value.filesystem.removal_renames_held_files = true;
  absl::StatusOr<FileDescriptor> opened =
      OpenNodeToServe(ctx.value, kIds[kSource], 0);
#else
  absl::StatusOr<FileDescriptor> opened = OpenNode(ctx.value, kIds[kSource], 0);
#endif

  if (opened.ok()) {
    CheckOpened(*opened);
  } else {
    CheckRefused(opened.status(), named);
  }
#ifdef VACUITY_ACCEPT
  // Opened, or known to be gone; or neither, where the root says ESTALE too.
  bool accepted = opened.ok() || !g_names.db.rows[kSource].present;
  if (g_identities.stale > kRoot ? g_identities.said_may_be_gone : accepted) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (!opened.ok() && g_names.db.rows[kSource].present &&
      !g_identities.said_may_be_gone) {
    Check(false, "vacuity-refuse");
  }
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
