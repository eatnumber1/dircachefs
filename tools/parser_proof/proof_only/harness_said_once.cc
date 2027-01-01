// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SaidOnce (dcfs/said_once.h), proved as it is: of any key, the first who asks
// is told that it is new, and the next is not.
//
// And it locks its mutex once for each question and gives it back: what is
// planted here shows that the stand-in of the mutex (mutex_stubs.cc), which the
// proofs of the requests that refuse a stub link too, says so if not.
//
// Not covered: a second key, for which the table hashes, which crux cannot
// follow (the tests of a mount count the lines: deployment_test and
// subvolume_test); two threads, which the mutex is for.

#include PROVED_HEADER

#include <cstdint>

#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// Never destroyed: absl's mutex then asks for its deadlocks.
union Storage {
  Storage() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  SaidOnce<int64_t> value;
};

void Prove() {
  Storage said;
  new (&said.value) SaidOnce<int64_t>();
  auto key = static_cast<int64_t>(Any64("key"));
  bool first = said.value.FirstTime(key);
  Check(first, "not-told-first");
#ifdef VACUITY_ACCEPT
  if (first) Check(false, "vacuity-accept");
#endif
  bool again = said.value.FirstTime(key);
  Check(!again, "told-twice");
#ifdef VACUITY_REFUSE
  if (!again) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
