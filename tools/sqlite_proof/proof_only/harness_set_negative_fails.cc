// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// SetNegative (dcfs/metadata_cache.cc) of a name that is in the cache, while
// any one of the system calls that SQLite makes for it fails with EIO, or none:
// all or nothing. If it says OK the name is absent; if it says an error a call
// did fail, and the name is what it was; and the other name is as it was. (OK
// after a failure is right: SQLite goes on when it cannot give a lock back.)
// Which calls these are: docs/plan/notes/sqlite-proof-2026-12-26.md.
#include <cstdint>

#include "bedrock/proof/crucible.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

void Prove() {
  g_os.fail_at = CrucibleInt64("the call that fails");
  CrucibleAssume(static_cast<uint8_t>(g_os.fail_at >= 0), "", 0);
  g_os.armed = true;
  bool set = SetNegative(World(), 1, kPresent).ok();
  g_os.armed = false;
  Check(set || g_os.failed, "an-error-with-no-failure");
  CheckLookup(kPresent,
              set ? LookupResult::Kind::kNegative : LookupResult::Kind::kFound,
              "all-or-nothing");
  CheckLookup(kAbsent, LookupResult::Kind::kNegative, "another-name");
#ifdef VACUITY_ACCEPT
  Check(!set || g_os.failed, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(set, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
