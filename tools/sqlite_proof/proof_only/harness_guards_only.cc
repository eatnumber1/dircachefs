// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What BeginGuardsOnly (dcfs/metadata_cache.cc) and the end of its Mutation do
// to the fill guards, while two of them are in flight, of one id or, with
// TWO_IDS, of two, and either one ends first. While one is in flight, no fill
// of its id may record, and guards_only counts it once. After the last end of
// an id, neither map has an entry of it, a fresh fill may record, and one that
// began before that end may not.
#include <array>
#include <cstddef>

#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"

namespace dcfs {
namespace {

// Our choice: an id that the setup gives no inode (kWorldRows).
constexpr InodeId kFirst = 30;
// Our choice: room in guards_only for more than the two ids at most.
constexpr size_t kRoom = 8;
// Our choice: with TWO_IDS the second is of another id, the next one, in a run
// of its own.
#ifdef TWO_IDS
constexpr InodeId kSecond = 31;
#else
constexpr InodeId kSecond = kFirst;
#endif

void CheckInFlight(Context &ctx, InodeId id) {
  Check(!CanFill(ctx, BeginFill(ctx), id), "fills-while-in-flight");
  auto inflight = ctx.fills.inflight.find(id);
  Check(inflight != ctx.fills.inflight.end() && inflight->second == 1,
        "the-other-not-in-flight");
  auto only = ctx.fills.guards_only.find(id);
  Check(only != ctx.fills.guards_only.end() && only->second == 1,
        "the-other-not-counted");
}

// `before` began before the last end of `id`.
void CheckEnded(Context &ctx, InodeId id, CacheFill before) {
  Check(!ctx.fills.inflight.contains(id), "in-flight-after-the-end");
  Check(!ctx.fills.guards_only.contains(id), "counted-after-the-end");
  Check(!CanFill(ctx, before, id), "a-fill-from-before-the-end");
  Check(CanFill(ctx, BeginFill(ctx), id), "no-fill-after-the-end");
}

void EndBoth(Context &ctx, Mutation &ends, InodeId ended, Mutation &stays,
             InodeId stayed) {
  CacheFill before_the_first = BeginFill(ctx);
  ends.End();
  CheckInFlight(ctx, stayed);
  if (ended != stayed) CheckEnded(ctx, ended, before_the_first);
  CacheFill between = BeginFill(ctx);
  stays.End();
  CheckEnded(ctx, stayed, between);
}

// Not covered: other ids than these; a Mutation of several ids, or of one
// named twice; three at once; one of BeginMutation beside these; a mountpoint
// or a late hidden file; a `touched` that is full and pruned; and a move of a
// Mutation beyond what BeginGuardsOnly's return does.
void Prove() {
  Context &ctx = World();
  Mutation first = BeginGuardsOnly(ctx, std::array{kFirst});
  Mutation second = BeginGuardsOnly(ctx, std::array{kSecond});
  if (CrucibleInt64("the second ends first") != 0) {
    EndBoth(ctx, second, kSecond, first, kFirst);
  } else {
    EndBoth(ctx, first, kFirst, second, kSecond);
  }
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace

// Room for both ids, as the setup makes in the other maps of the guards: a
// table that grows takes its seed from an address, which crux has no number
// for.
void EndOfSetup() { World().fills.guards_only.reserve(kRoom); }

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
