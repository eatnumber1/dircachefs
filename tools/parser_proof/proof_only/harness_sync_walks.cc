// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The walks of a sync point that fsyncs each object (dcfs/sync_point.cc, as it
// is, from its first Step to its last: Step, LookOn, Look, Walk,
// ClearNewObjects and ClearCoveredObjects), over a dirty table of two or three
// rows, for crux-llvm, over the stubs of the table and of the looks at one row
// (sync_table_stubs.cc).

// Proved, for two rows of any of the kinds and fates of kCases, and for one
// such row between two of five that end a step or go. The point looks at every
// row that is there, but for a file's that has failed: first at the directories
// changed since their create, then, if there is a new object, at all the
// directories, and last at the others. In each of these walks it passes a row
// once. The new objects whose directories' fsyncs cover them go only after the
// changed directories, and before the others; where a name does not bring its
// object, none is asked for. A directory that was synced is
// come back to, a row that is found to stand for nothing goes in the same step,
// the point counts what it clears itself, and it ends.

// The rows and their fates are no symbols: the run goes through them all. Those
// that are left out: a new or a changed file that is synced and stays, which a
// walk cannot tell from a written one.

// Not covered: more rows than three, so neither a step that ends because it has
// looked at enough rows (kLooksPerStep) nor the next one, which goes on from
// there; rows that come or go between two steps by other requests; a call that
// fails, which ends the point; a directory that has to wait for more than one
// sync; that the statements find what the table has (sql tests); and a backing
// filesystem that is asked for a name, which only ends a step.
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_table_ghost.h"

namespace dcfs {
namespace {

// A T that is never constructed, for a reference that nothing looks behind.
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

struct Case {
  mode_t mode;
  DirtyNeeds needs;
  Fate fate;
};
constexpr std::array kCases = {
    // Changed directories.
    Case{.mode = S_IFDIR, .needs = DirtyNeeds::kChanged, .fate = Fate::kPassed},
    Case{.mode = S_IFDIR, .needs = DirtyNeeds::kChanged, .fate = Fate::kSynced},
    Case{.mode = S_IFDIR,
         .needs = DirtyNeeds::kChanged,
         .fate = Fate::kSyncedAndStays},
    Case{.mode = S_IFDIR, .needs = DirtyNeeds::kFailed, .fate = Fate::kPassed},
    // New directories.
    Case{.mode = S_IFDIR, .needs = DirtyNeeds::kCreated, .fate = Fate::kPassed},
    Case{.mode = S_IFDIR, .needs = DirtyNeeds::kCreated, .fate = Fate::kSynced},
    Case{.mode = S_IFDIR,
         .needs = DirtyNeeds::kCreated,
         .fate = Fate::kCoveredNew},
    // New files.
    Case{.mode = S_IFREG, .needs = DirtyNeeds::kCreated, .fate = Fate::kPassed},
    Case{.mode = S_IFREG, .needs = DirtyNeeds::kCreated, .fate = Fate::kSynced},
    Case{.mode = S_IFREG,
         .needs = DirtyNeeds::kCreated,
         .fate = Fate::kCoveredNew},
    // Others.
    Case{.mode = S_IFREG, .needs = DirtyNeeds::kWritten, .fate = Fate::kPassed},
    Case{.mode = S_IFREG, .needs = DirtyNeeds::kWritten, .fate = Fate::kSynced},
    Case{.mode = 0, .needs = DirtyNeeds::kChanged, .fate = Fate::kOutlived},
    Case{.mode = S_IFREG, .needs = DirtyNeeds::kFailed, .fate = Fate::kPassed},
    // Those of a kind above that are synced and stay, and changed files.
    Case{.mode = S_IFDIR,
         .needs = DirtyNeeds::kCreated,
         .fate = Fate::kSyncedAndStays},
    Case{.mode = S_IFREG,
         .needs = DirtyNeeds::kWritten,
         .fate = Fate::kSyncedAndStays},
    Case{.mode = S_IFREG, .needs = DirtyNeeds::kChanged, .fate = Fate::kPassed},
    Case{.mode = S_IFREG, .needs = DirtyNeeds::kChanged, .fate = Fate::kSynced},
};
// The first row's case, and the third's, if there is a third.
constexpr size_t kFirst = FIRST;
constexpr size_t kThird = THIRD;
constexpr size_t kNoRow = kCases.size();

// Each step but the last syncs one row, or clears it.
constexpr int kMostSteps = static_cast<int>(kTableRows) + 1;

// What the point has made of the rows, once it has ended.
void CheckEnd(const SyncPoint &point) {
  int64_t covered = 0;
  for (const GhostRow &one : g_table.rows) {
    bool failed_file =
        one.row.needs == DirtyNeeds::kFailed && !S_ISDIR(one.row.mode);
    Check(!one.there || failed_file || one.passed > 0, "a-row-not-looked-at");
    Check(!one.there || one.fate != Fate::kCoveredNew,
          "a-covered-new-object-left");
    if (one.fate == Fate::kCoveredNew || one.fate == Fate::kOutlived) {
      ++covered;
    }
#ifdef VACUITY_REFUSE
    // One that the point leaves.
    if (one.there && failed_file) Check(false, "vacuity-refuse");
#endif
  }
  // (What an fsync cleared is counted by the look.)
  Check(point.cleared() == covered, "count");
}

// Whether a row is a new object that its directory's fsync covers.
bool AnyCovered() {
  return std::ranges::any_of(g_table.rows, [](const GhostRow &one) {
    return one.there && one.fate == Fate::kCoveredNew;
  });
}

void Prove(const std::array<size_t, kTableRows> &cases) {
  AssertMayWaitForDisk();
  Request state;
  g_table = {};
  g_table.began = Any64("began");
  for (size_t i = 0; i < kTableRows; ++i) {
    if (cases[i] == kNoRow) {
      g_table.rows[i].there = false;
      continue;
    }
    const Case &one = kCases[cases[i]];
    if (one.needs == DirtyNeeds::kCreated) g_table.any_new = true;
    // (A row's age is for the looks to judge.)
    g_table.rows[i] = {.row = {.id = static_cast<InodeId>((2 * i) + 2),
                               .mode = one.mode,
                               .needs = one.needs,
                               .seq = 1},
                       .fate = one.fate};
  }
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};

  // Where no name brings its object, none is covered.
  g_table.name_brings_object = AnyCovered() || Either("name-brings-object");
  ctx.value.filesystem.name_brings_object = g_table.name_brings_object;

  SyncPoint point(DirtyBounds{.mutation = 1, .atime = 1});
  bool more = true;
  for (int i = 0; more && i < kMostSteps; ++i) {
    absl::StatusOr<bool> step = point.Step(ctx.value, state);
    Check(step.ok(), "a-step-failed");
    more = step.ok() && *step;
    for (const GhostRow &one : g_table.rows) {
      Check(!one.there || one.fate != Fate::kOutlived || one.passed == 0,
            "an-outlived-row-left");
    }
  }
  Check(!more, "the-point-ends");
  CheckEnd(point);
}

}  // namespace
}  // namespace dcfs

int main() {
  // (Few in one run: what crux keeps of each makes the next slower.)
  for (size_t second = 0; second < dcfs::kCases.size(); ++second) {
    dcfs::Prove({dcfs::kFirst, second, dcfs::kThird});
  }
#ifdef VACUITY_ACCEPT
  dcfs::Check(false, "vacuity-accept");
#endif
  return 0;
}
