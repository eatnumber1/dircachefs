// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// AtimesNotDue (dcfs/atimes_not_due.h), proved as it is: of any two times kept
// one after the other, and any key asked for, what is found is the last time
// kept with that key. The second is always found; the first may be lost to it,
// and is never found with another inode or another count of changes. Nothing is
// found where nothing was kept. And each lock is taken once and given back
// (mutex_stubs.cc).
//
// Two are enough: a part of the table holds one note, whichever was there.
//
// Not covered: two threads, which the mutexes are for.

#include PROVED_HEADER

#include <cstdint>
#include <optional>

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
  AtimesNotDue value;
};

bool Same(const AtimesNotDue::Key &a, const AtimesNotDue::Key &b) {
  return a.id == b.id && a.changes == b.changes;
}

AtimesNotDue::Key AnyKey() {
  AtimesNotDue::Key key = {.id = static_cast<int64_t>(Any64("id")),
                           .changes = static_cast<int64_t>(Any64("changes"))};
  Assume(key.id != 0);  // no inode has it
  return key;
}

void Prove() {
  Storage notes;
  new (&notes.value) AtimesNotDue();
  AtimesNotDue::Key asked = AnyKey();
  Check(!notes.value.Find(asked).has_value(), "found-what-was-not-kept");
  AtimesNotDue::Key first = AnyKey();
  AtimesNotDue::Key second = AnyKey();
  auto first_atime = static_cast<int64_t>(Any64("first-atime"));
  auto second_atime = static_cast<int64_t>(Any64("second-atime"));
  notes.value.Keep(first, first_atime);
  notes.value.Keep(second, second_atime);
  std::optional<int64_t> found = notes.value.Find(asked);
  if (Same(asked, second)) {
    Check(found == second_atime, "last-note-not-found");
  } else if (found.has_value()) {
    Check(Same(asked, first) && *found == first_atime, "found-of-another");
#ifdef VACUITY_ACCEPT
    Check(false, "vacuity-accept");
#endif
  } else {
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
