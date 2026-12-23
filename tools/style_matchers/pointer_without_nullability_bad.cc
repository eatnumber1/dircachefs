// Known-bad input of pointer_without_nullability.query.
#include <memory>

struct Holder {
  int *field;  // HIT
  std::unique_ptr<int> owned;  // HIT
};

int *Returned();  // HIT
void Parameter(const char *name);  // HIT

// A smart pointer behind an alias, written as the alias (an alias of a raw
// pointer hides the pointer and is not seen, as the query says).
using Owned = std::unique_ptr<int>;
void TakesAlias(Owned owned);  // HIT
