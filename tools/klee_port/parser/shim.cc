// EXPERIMENT (klee-llvm22): lane 113's crux-llvm harnesses call crucible_*;
// these are their meanings for KLEE. A failed check is a KLEE error.
#include <cstddef>
#include <cstdint>

#include "klee/klee.h"

extern "C" {
void crucible_assume(uint8_t x, const char *, int) { klee_assume(x); }
void crucible_assert(uint8_t x, const char *file, int line) {
  if (!x) klee_report_error(file, line, "check failed", "check");
}
void crucible_havoc_memory(void *p, size_t len) {
  klee_make_symbolic(p, len, "havoc");
}
}
