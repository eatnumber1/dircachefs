// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// CachedLookup (dcfs/metadata_cache.cc) over the real SQLite: for every nodeid
// of a parent and every name of two bytes, it answers what the rows of
// cache_world.cc say. A parent that has no row is an error or has nothing
// known. Of the four states of a name the rows have two, present and absent,
// and no directory whose listing is complete. No system call is made to fail.
#include <array>
#include <cstdint>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"

namespace dcfs {
namespace {

void Prove() {
  std::array<char, 2> bytes = AnyName();
  std::string_view name(bytes.data(), bytes.size());
  int64_t parent = CrucibleInt64("parent");
  if (parent == 1) {
    CheckLookup(name, KnownOf(name), "of-the-root");
#ifdef VACUITY_ACCEPT
    Check(name != kPresent, "vacuity-accept");
#endif
    return;
  }
  absl::StatusOr<LookupResult> known = CachedLookup(World(), parent, name);
  Check(!known.ok() || known->kind == LookupResult::Kind::kUnknown,
        "of-no-directory");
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
