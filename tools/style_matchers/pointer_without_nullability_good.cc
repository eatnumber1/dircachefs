// Known-good input of pointer_without_nullability.query: every pointer says
// whether it may be null; references and non-pointers need nothing.
#include <memory>

#include "absl/base/nullability.h"

struct Holder {
  int *absl_nonnull field;
  std::unique_ptr<int> absl_nullable owned;
  int &reference;
  int value;
};

int *absl_nullable Returned();
void Parameter(const char *absl_nonnull name, const int &reference);

// The struct that ABSL_FLAG makes has a function that takes a pointer, which
// nobody writes and nobody can annotate.
struct AbslFlagDefaultGenForverbose {
  static void Gen(void *place);
};

// A lambda that captures `this` (by name or by [&]) has a pointer field of its
// closure that nobody writes and nobody can annotate.
class Counter {
 public:
  int Run() {
    auto by_this = [this] { return count_; };
    auto by_reference = [&] { return count_ + 1; };
    return by_this() + by_reference();
  }

 private:
  int count_ = 0;
};
