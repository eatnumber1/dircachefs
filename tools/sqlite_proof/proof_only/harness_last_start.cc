// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of the reads of cache_state
// (dcfs/migrate.h), over the real SQLite: for every one of the eight getters,
// and while any one of the system calls that SQLite makes for it fails with
// EIO, or none. It gives what the row says, and an error is of a call that
// failed. With NEVER_STARTED the row has no boot, mount or mapping of ids. The
// connection has read nothing since the last change, so that it reads the
// files.
#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/sqlite.h"
#include "dcfs/migrate.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

#ifdef NEVER_STARTED
constexpr LastStart kLast = {.clean = kLastStart.clean,
                             .owed = kLastStart.owed,
                             .closed = kLastStart.closed};
#else
constexpr LastStart kLast = kLastStart;
#endif

// Whether `read` is `expected`, or its error.
template <typename T, typename E>
absl::StatusOr<bool> Is(const absl::StatusOr<T> &read, E expected) {
  if (!read.ok()) return read.status();
  return *read == expected;
}

// The getters.
enum class Getter : int64_t {
  kSchemaVersion,
  kSource,
  kClean,
  kBoot,
  kMount,
  kOwed,
  kIdMap,
  kClosed,
};

// Whether the getter `which` gives what kLast says, or its error.
absl::StatusOr<bool> Read(sqlite3::Connection &db, Getter which) {
  switch (which) {
    case Getter::kSchemaVersion:
      return Is(GetSchemaVersion(db), kSchemaVersion);
    case Getter::kSource:
      return Is(GetSourceIdentity(db), kSource);
    case Getter::kClean:
      return Is(GetCleanShutdown(db), kLast.clean);
    case Getter::kBoot:
      return Is(GetBootId(db), kLast.boot);
    case Getter::kMount:
      return Is(GetMountId(db), kLast.mount);
    case Getter::kOwed:
      return Is(GetSyncOwed(db), kLast.owed);
    case Getter::kIdMap:
      return Is(GetSourceIdMap(db), kLast.id_map);
    case Getter::kClosed:
      return Is(GetClosedMountpoints(db), kLast.closed);
  }
  return false;
}

// Not covered: what harness_get_row.cc does not; no row, or one that holds what
// dcfs never writes; and texts of another length.
void Prove() {
#ifdef NEVER_STARTED
  absl::Status forgotten = ForgetLastStart(World());
  Check(forgotten.ok(), "the-change-before");
#endif
  auto which = static_cast<Getter>(CrucibleInt64("the getter"));
  CrucibleAssume(
      which >= Getter::kSchemaVersion && which <= Getter::kClosed ? 1 : 0,
      "a getter", 0);
  g_os.fail_at = CrucibleInt64("the call that fails");
  g_os.armed = true;
  absl::StatusOr<bool> right = Read(BehindWorld().db, which);
  g_os.armed = false;
  if (!right.ok()) {
    Check(g_os.failed && !absl::IsNotFound(right.status()),
          "an-error-with-no-failure");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(*right, "the-value");
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
