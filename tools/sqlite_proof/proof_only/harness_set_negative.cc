// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// SetNegative (dcfs/metadata_cache.cc) over the real SQLite and its write-ahead
// log: it succeeds for every name of two bytes, a new one or one that the cache
// has, and then that name is known to be absent and the two names in the cache
// are else as they were. Two runs, for one takes more than 13 GB: IN_THE_CACHE
// is of the names that the cache has, and the other of the rest.
#include <array>
#include <cstdint>
#include <string_view>

#include "bedrock/proof/crucible.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"

namespace dcfs {
namespace {

void Prove() {
  std::array<char, 2> bytes = AnyName();
  std::string_view name(bytes.data(), bytes.size());
#ifdef IN_THE_CACHE
  bool of_this_run = name == kPresent || name == kAbsent;
#else
  bool of_this_run = name != kPresent && name != kAbsent;
#endif
  CrucibleAssume(static_cast<uint8_t>(of_this_run), "", 0);
  bool set = SetNegative(World(), 1, name).ok();
  Check(set, "set");
  CheckLookup(name, LookupResult::Kind::kNegative, "absent");
  CheckLookup(kPresent,
              name == kPresent ? LookupResult::Kind::kNegative
                               : LookupResult::Kind::kFound,
              "another-name");
  CheckLookup(kAbsent, LookupResult::Kind::kNegative, "a-name-already-absent");
#ifdef VACUITY_ACCEPT
  Check(!set, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
