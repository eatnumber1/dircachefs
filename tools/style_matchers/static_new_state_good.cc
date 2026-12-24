// Known-good input of static_new_state.query: state behind a function as an
// absl::NoDestructor, a local made by `new` that is owned, and a static that
// is not made by `new`.
#include <deque>
#include <memory>

#include "absl/base/no_destructor.h"

namespace dcfs {

using Faults = std::deque<int>;

Faults &PendingState() {
  static absl::NoDestructor<Faults> faults;
  return *faults;
}

std::unique_ptr<Faults> Owned() {
  Faults *made = new Faults();
  return std::unique_ptr<Faults>(made);
}

int CallCounter() {
  static int calls = 0;
  return ++calls;
}

}  // namespace dcfs
