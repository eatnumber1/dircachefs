// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of the writes of cache_state
// (dcfs/migrate.h), over the real SQLite: of the setter that a macro names, in
// a transaction, as dcfs calls each, while any one system call of SQLite's
// fails with EIO, or none. Once it says OK, its getter gives what was set, and
// the others what they did. Without OK, which is of a call that failed, all
// give what they did.
#include "absl/status/status.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/sqlite.h"
#include "dcfs/migrate.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

// Set: the call, which makes `last` what is to be read after it.
#ifdef SET_CLEAN_SHUTDOWN
absl::Status Set(sqlite3::Connection &db, LastStart &last) {
  last.clean = !last.clean;
  return SetCleanShutdown(db, last.clean);
}
#elif defined(SET_BOOT_ID)
absl::Status Set(sqlite3::Connection &db, LastStart &last) {
  last.boot = "fedcba98-7654-3210-fedc-ba9876543210";
  return SetBootId(db, *last.boot);
}
#elif defined(SET_MOUNT_ID)
absl::Status Set(sqlite3::Connection &db, LastStart &last) {
  last.mount = kLastStart.mount.value_or(0) + 1;
  return SetMountId(db, *last.mount);
}
#elif defined(SET_SYNC_OWED)
absl::Status Set(sqlite3::Connection &db, LastStart &last) {
  last.owed = !last.owed;
  return SetSyncOwed(db, last.owed);
}
#elif defined(SET_SOURCE_ID_MAP)
absl::Status Set(sqlite3::Connection &db, LastStart &last) {
  last.id_map = "n\nunmapped shown as 65534 65533";
  return SetSourceIdMap(db, *last.id_map);
}
#elif defined(FORGET_SOURCE_ID_MAP)
absl::Status Set(sqlite3::Connection &db, LastStart &last) {
  last.id_map.reset();
  return ForgetSourceIdMap(db);
}
#elif defined(SET_CLOSED_MOUNTPOINTS)
absl::Status Set(sqlite3::Connection &db, LastStart &last) {
  last.closed = "another-mountpoint-of-this-start";
  return SetClosedMountpoints(db, last.closed);
}
#endif

// Checks what the getters give, in World() and in another connection, which
// reads the files.
void CheckLastStart(const LastStart &last) {
  Check(LastStartIs(World(), last) && LastStartIs(Reader(), last),
        "the-last-start");
}

// Not covered: what harness_get_row.cc does not; no row; the other tables; a
// setter alone, in no transaction, which dcfs never calls; and any other value.
void Prove() {
  LastStart last = kLastStart;
  g_os.fail_at = CrucibleInt64("the call that fails");
  g_os.armed = true;
  sqlite3::Connection &db = World().db;
  absl::Status set = db.Transaction([&] { return Set(db, last); });
  g_os.armed = false;
  if (!set.ok()) {
    Check(g_os.failed && !absl::IsNotFound(set), "an-error-with-no-failure");
    CheckLastStart(kLastStart);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  CheckLastStart(last);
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
