#include "klee/klee.h"

/* One symbolic x; the assertion fails only for x == 5. */
int main(void) {
  int x;
  klee_make_symbolic(&x, sizeof x, "x");
  if (x == 5)
    klee_assert(0);
  return 0;
}
