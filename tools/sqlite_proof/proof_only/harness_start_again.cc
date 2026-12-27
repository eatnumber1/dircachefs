// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What a start reads of an existing cache of an NFS export, before it changes
// any (Migrate, dcfs/migrate.cc), over the real SQLite, while any one system
// call fails with EIO, or none: the schema's version, the root's row, and the
// rows that it asks SOURCE about, as the database has them, the oldest first,
// and none that is dirty (DIRTY_BEFORE: the first is; ALL_DIRTY: all are, and
// so is the root, so that nothing shows whose the cache is). An error is of a
// call that failed, or what SOURCE's answer was.
#include <cstddef>
#include <span>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

constexpr SourceIdentity kNfs = {.kind = SourceIdentity::Kind::kNfs};

// The rows that the start is to ask about: from this one of kWorldRows on. The
// ones before it that have times are dirty.
#ifdef ALL_DIRTY
constexpr size_t kFirst = 4;
#elif defined(DIRTY_BEFORE)
constexpr size_t kFirst = 3;
#else
constexpr size_t kFirst = 2;
#endif

// One run of all the calls that may fail takes 26 GB: so one is of those before
// this one, and one of the others, and of no failure.
constexpr int kFirstLateCall = 14;
#ifdef EARLY_CALLS
constexpr bool kEarly = true;
#else
constexpr bool kEarly = false;
#endif

bool IsRow(const CachedObject &object, const WorldRow &row) {
  if (object.ino != row.backing_ino ||
      object.ctime != absl::TimeFromTimespec(row.times.ctime)) {
    return false;
  }
  if (row.handle == 0) return object.handle.bytes.empty();
  return object.handle.handle_type == 1 && object.handle.bytes.size() == 1 &&
         object.handle.bytes.front() == row.handle;
}

// The row that the start is to ask about next.
size_t g_next = kFirst;

// SOURCE has nothing of any row but the last, of which it says an error: the
// start ends there.
absl::StatusOr<ObjectNow> LookAt(const CachedObject &object) {
  Check(g_next < kWorldRows.size() && IsRow(object, kWorldRows[g_next]),
        "the-rows-to-try");
  ++g_next;
  if (g_next == kWorldRows.size()) return AbortedErrorBuilder();
  return ObjectNow::kNoAnswer;
}

// With none to ask about, all that is left is a cold cache.
absl::Status StartCold(std::string_view) {
  Check(kFirst == kWorldRows.size(), "a-cold-cache");
  return AbortedErrorBuilder();
}

// Not covered: what harness_get_row.cc does not; a database of the first
// schema, or a later one; a root whose times are not known, or that is not
// dirty, or that is another than SOURCE's; what is read as its generation, or
// as its change time but that it is not SOURCE's; and more rows than a start
// asks about.
void Prove() {
  Context &ctx = World();
  absl::Status made = SetSource(ctx, kNfs);
  Check(made.ok(), "the-source-before");
  absl::Status known = KnowRootTimes(ctx);
  Check(known.ok(), "the-times-before");
  for (const WorldRow &row : std::span(kWorldRows).first<kFirst>()) {
    if (!row.valid) continue;
    absl::Status marked = MarkSyncFailed(ctx, row.id, 1);
    Check(marked.ok(), "the-dirty-row-before");
  }
  // Its change time is not the row's: the row is dirty, so that shows nothing.
  RootIdentity root = RootOf(kNfs);
  root.btime = absl::TimeFromTimespec(kRootBtime);
  root.ctime = absl::TimeFromTimespec(kRootBtime);
  StartFacts facts = {.boot_id = "fedcba98-7654-3210-fedc-ba9876543210",
                      .mount_id = kLastStart.mount.value_or(0),
                      .look_at = LookAt,
                      .may_start_cold = StartCold};
  g_os.fail_at = CrucibleInt64("the call that fails");
  CrucibleAssume((g_os.fail_at < kFirstLateCall) == kEarly ? 1 : 0,
                 "one of the calls of this run", 0);
  g_os.armed = true;
  absl::Status started = Migrate(BehindWorld().db, root, facts);
  g_os.armed = false;
  if (absl::IsAborted(started)) {
    Check(g_next == kWorldRows.size(), "not-asked-about-all");
#ifdef VACUITY_ACCEPT
    Check(false, "vacuity-accept");
#endif
    return;
  }
  Check(g_os.failed, "an-error-with-no-failure");
  Check(!absl::IsNotFound(started), "a-failure-told-as-not-found");
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
