// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An object opened by its row (dcfs/backing.cc: OpenNode and OpenNodeToServe,
// as they are, with OpenOnce, Reach, AskOpened, FindByName, ReachByName,
// VerifyBackingIdentity, IsBareEstale, GoneWithItsName, CheckNameHoldsAnother,
// ForgetIfGone, ForgetGone and ForgetStale), for crux-llvm, over the stubs of
// the cache's rows and names, the handles and the backing filesystem's calls
// (identity_stubs.cc, which says what is taken for true of that).
//
// Proved for the root, for a file or directory in it, and for one that is two
// directories further down, for any inode numbers, generations and birth times,
// whichever of the objects are there, whether or not dcfs reads the generation
// from the handle, and whatever fails:
// - a descriptor is of the object of the row, or of one that has the same
//   handle, inode number, generation and birth time as far as each is told;
// - a row goes only if its object is gone, a directory's on the way up too;
// - ESTALE is said of no object that is there and that the cache has a name of;
// - after an ESTALE that is no doubt (MayBeGone) the row is gone, and after any
//   other error that a bare ESTALE ends in, the attributes are unknown;
// - an error says that it is of a stale handle (OfAStaleHandle) exactly if the
//   handle of what is opened answered a bare ESTALE and its row is still there,
//   where no statement of the database fails;
// - the names on the way up are asked for after a bare ESTALE alone;
// - where dcfs opens by the name first, the names that the cache lost are asked
//   for before any name is, and no descriptor is returned if that ended early;
// - what the row says is compared with what was read after the fill's snapshot.
//
// A run is for one level that is opened (LOWEST: 0 to 2, or 3 for the root),
// for the lowest one from there up that answers no bare ESTALE (STALE_LEVELS; 4
// if the root does too), and for whether that one is found to be replaced
// (REPLACED); BY_NAME is for a source where dcfs opens by the name first. The
// runs are all cases together. SYMLINK is for the target of a symlink in the
// root (BeginReadSymlink, AskSymlink and EndReadSymlink), which is told only if
// it was read through such a descriptor; the way up is OpenNode's. ATTRIBUTES
// is the same for the attributes of an object in the root, or of the root
// (StatNode, which is BeginReadAttrs, AskAttrs and EndReadAttrs), and WAITING
// for one that a coroutine opens (CoOpenNode, which has the first two of
// these). Not covered
// there: what others do between the three, an ESTALE of the readlinkat itself,
// which is told as it is, a descriptor that dcfs holds, and that the attributes
// are told as SettleStat leaves them where dcfs has hidden files (NFS).
//
// ASK is for IsGoneOnServer, of a directory that answered ESTALE before: it is
// said to be gone only if it is, or its row is; the names on the way up are
// looked at only after the client was made to ask the server for them; and no
// row changes. That it says so of one that is gone is shown by the vacuity's
// run alone, as each call may fail.
//
// Not covered: an object in one directory of the root, and one further down
// (each directory is a turn of the same loop); a way up that comes back to
// where it was; that the opens have the caller's flags; the reads of a
// generation, a birth time and a handle (ReadGeneration, KnownBtime,
// FileHandle); ReconcileAttrs; names that lead elsewhere than the
// cache has them, by a change that dcfs did not make; that a name's directory
// has a row, which the schema's foreign key gives; that the payloads are still
// on the status that the caller gets, and MayBeGone and OfAStaleHandle, which
// read them; AskForLostNames itself, and a row that goes while it asks, as that
// of a directory that is gone may, with what is below it; descriptors left
// open.

#include <asm-generic/errno.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/handle_identity.h"
#include "dcfs/inline_io.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "ringwork/co.h"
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
  g_identities.lowest = LOWEST;
  g_identities.stale = STALE_LEVELS;
  g_identities.root_known = Either("root-known");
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

// The row of what is opened. The root's is always there (LevelOf).
Row OpenedRow() {
  constexpr size_t kLevel = LOWEST;
  if (kLevel == kRoot) return {.known = g_identities.root_known};
  return g_names.db.rows[kWayUp[kLevel]];
}

[[maybe_unused]] void CheckOpened(int number) {
  constexpr size_t kLevel = LOWEST;
  Check(number == DescriptorOf(kLevel, Reaches::kByHandle),
        "descriptor-of-something-else");
  if (kLevel == kRoot) return;
  const Level &of = g_identities.levels[kLevel];
  Check(!ReachesAnother(kLevel) || !ToldApart(of.row, of.another),
        "descriptor-of-another");
  Check(OpenedRow().present, "descriptor-without-a-row");
}

// `named`: whether the cache had a name of it.
[[maybe_unused]] void CheckRefused(const absl::Status &refused, bool named) {
  Row row = OpenedRow();
  absl::StatusOr<int> error = GetErrnoFromStatus(refused);
  bool stale = error.ok() && *error == ESTALE;
  // ESTALE is said of what is gone, or of what no name leads to.
  Check(!stale || !IsThere(LOWEST) || !named, "estale-of-what-is-there");
  if (stale && !g_identities.said_may_be_gone) {
    Check(!row.present, "row-of-what-is-gone-left");
  }
  if (g_identities.said_may_be_gone && !g_identities.failed) {
    Check(row.present && !row.known, "known-though-undecided");
  }
  if (g_identities.said_stale && !g_identities.failed) {
    Check(!row.present || !row.known, "known-after-a-stale-handle");
  }
  if (!g_identities.failed) {
    bool kept = g_identities.said_stale && row.present;
    Check(!kept || g_identities.said_of_a_stale_handle,
          "stale-handle-not-told");
    Check(kept || !g_identities.said_of_a_stale_handle,
          "stale-handle-told-of-another");
  }
}

// (For SYMLINK.)
[[maybe_unused]] absl::StatusOr<std::string> ReadSymlink(Context &ctx,
                                                         InodeId id) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  ASSIGN_OR_RETURN(SymlinkQuestion question, BeginReadSymlink(ctx, state, id));
  InlineIo io;
  co::Request<SymlinkAnswer> request(io, AskSymlink(ctx, question));
  request.Start();
  Check(request.result().has_value(), "no-end");
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access): checked right above
  SymlinkAnswer answer = *std::move(request.result());
  return EndReadSymlink(ctx, state, std::move(question), std::move(answer));
}

#ifdef ASK
// Any InvalidateInode or MarkAttrsUnknown would change these.
void ProveAsked(Context &ctx) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request own{.first_backing_call = "first"};
  constexpr size_t kLevel = LOWEST;
  g_identities.asks_again = true;
  Row before = OpenedRow();

  bool gone = IsGoneOnServer(ctx, own, kIds[kWayUp[kLevel]]);

  Check(!gone || !IsThere(kLevel) || !before.present, "gone-though-there");
  Check(!g_identities.a_row_changed, "row-changed");
#ifdef VACUITY_ACCEPT
  // (None is known to be gone where the root says ESTALE too.)
  Check(gone == (g_identities.stale > kRoot), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(gone, "vacuity-refuse");
#endif
}
#endif

#ifndef ASK
void ProveOpened(Context &ctx) {
  AssertMayWaitForDisk();
#ifndef SYMLINK
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
#endif
  // The root needs no name.
  constexpr size_t kLevel = LOWEST;
  constexpr InodeId kId = kLevel == kRoot ? kRootInode : kIds[kWayUp[kLevel]];
  bool named = kLevel == kRoot || g_identities.levels[kLevel].named;

#ifdef BY_NAME
  g_identities.by_name = true;
  ctx.filesystem.removal_renames_held_files = true;
  absl::StatusOr<FileDescriptor> opened = OpenNodeToServe(ctx, state, kId, 0);
#elif defined(SYMLINK)
  absl::StatusOr<std::string> opened = ReadSymlink(ctx, kId);
#elif defined(ATTRIBUTES)
  absl::StatusOr<struct statx> opened = StatNode(ctx, state, kId);
#elif defined(WAITING)
  InlineIo io;
  co::Request<absl::StatusOr<FileDescriptor>> request(
      io, CoOpenNode(ctx, state, kId));
  absl::StatusOr<FileDescriptor> opened = AnswerAtOnce(io, request);
#else
  absl::StatusOr<FileDescriptor> opened = OpenNode(ctx, state, kId, 0);
#endif

  if (opened.ok()) {
    Check(!g_identities.caller_killed, "opened-for-a-killed-caller");
#ifdef SYMLINK
    CheckOpened(g_identities.read_through);
#elif defined(ATTRIBUTES)
    CheckOpened(static_cast<int>(opened->stx_uid));
#else
    CheckOpened(NumberOf(*opened));
#endif
  } else {
    CheckRefused(opened.status(), named);
  }
#ifdef VACUITY_ACCEPT
  // Opened, or known to be gone; or neither, where the root says ESTALE too.
  bool accepted = opened.ok() || !OpenedRow().present;
  if (g_identities.stale > kRoot ? g_identities.said_may_be_gone : accepted) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (!opened.ok() && OpenedRow().present && !g_identities.said_may_be_gone &&
      !g_identities.caller_killed) {
    Check(false, "vacuity-refuse");
  }
#endif
}
#endif

void Prove() {
  AnyWayUp();

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  Events events;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.events = &events;
  if (Either("handles-hold-the-generation")) {
    ctx.value.filesystem.handle_format = HandleFormat::kExt4;
    // Such a handle reaches no object of another generation.
    // Pinned: HandleBytesTest.AWrongGenerationIsStale
    for (const Level &of : g_identities.levels) {
      Assume(of.another.gen == of.row.gen);
    }
  }
#ifdef ASK
  ProveAsked(ctx.value);
#else
  ProveOpened(ctx.value);
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
