// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs/backing.cc:LookAtSide, as it is, for an object that is a directory or
// none, below a name of mountpoints= or outside, known to be or not. Proved,
// whatever fails and whatever another request's look does at each wait: until
// the side is known, a request whose look failed finds the entry in
// `unsettled`, so that nothing is recorded with no dirty mark (rule C); OK says
// that the side is known and the entry gone; an error leaves it; and nothing
// below a name is recorded, nor what was read before the snapshot. Not covered:
// a way of more than one step (dir_cache_fs_nfs_test.cc), and a row that goes
// meanwhile.
#include <cstddef>
#include <string>

#include "absl/status/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/side_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

// chosen: as long as a string is that holds its text in itself.
constexpr size_t kNameLength = 22;

void CheckTheAnswer(const Context &ctx, bool is_ok, bool matters) {
  CheckNoneIsMisled(ctx);
  const MountpointNames &mountpoints = ctx.mountpoints;
  bool has_entry = mountpoints.unsettled.contains(kLookedAt);
  if (!matters) {
    Check(!g_side.asked, "asked-for-nothing");
  }
  if (!is_ok) {
    Check(has_entry, "failure-not-noted");
    Check(g_side.failed, "an-error-of-nothing");
    return;
  }
  if (!matters) return;
  Check(g_side.recorded || mountpoints.below.contains(kLookedAt),
        "side-not-known");
  Check(!has_entry, "entry-stays");
}

void Prove() {
  AssertMayWaitForDisk();
  XattrContext context;
  Context &ctx = context.get();
  bool has_names = Either("has-names");
  if (has_names) ctx.mountpoints.names.insert(std::string(kNameLength, 'm'));
  ctx.mountpoints.taken_out = Either("taken-out");
  bool marks = has_names || ctx.mountpoints.taken_out;

  g_side = {};
  g_side.is_directory = Either("directory");
  g_side.is_below = has_names && Either("below");
  if (g_side.is_below) ctx.mountpoints.ids.try_emplace(kTheName);
  if (g_side.is_below && Either("noted-as-below")) {
    ctx.mountpoints.below.insert(kLookedAt);
  }
  g_side.recorded = !g_side.is_below && Either("recorded");
  // Only a look leaves an entry, and none of an object that is no directory.
  g_side.owed = marks && g_side.is_directory && Either("earlier-look-failed");
  if (g_side.owed) ctx.mountpoints.unsettled.insert(kLookedAt);
  [[maybe_unused]] bool first = !g_side.recorded;
  [[maybe_unused]] bool owed = g_side.owed;

  Request request{.first_backing_call = "first"};
  absl::Status looked = LookAtSide(ctx, request, kLookedAt);

  CheckTheAnswer(ctx, looked.ok(), marks && g_side.is_directory);
#ifdef VACUITY_ACCEPT
  // The rarest OK: this look's own record, after one that failed.
  bool found_accept =
      looked.ok() && first && owed && g_side.recorded && g_side.read;
  Check(!found_accept, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(looked.ok(), "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
