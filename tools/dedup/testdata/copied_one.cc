// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Fixture of //tools/dedup:report_test, with copied_two.cc. It compiles only
// with the flags and the headers of its target.
#include "absl/numeric/bits.h"
#include "tools/dedup/testdata/copied.h"
#include "tools/dedup/testdata/made_copy.h"

#if COPIED_DEFINE + COPIED_LOCAL_DEFINE + COPIED_COPT != 3
#error "a flag of the target is missing"
#endif

int SumOfSquares(int count) {
  int total = 0;
  for (int i = 0; i < count; ++i) {
    if (i % 2 == 0) total += i * i;
  }
  return total;
}

int Unlike(unsigned value) {
  return MadeCopy(absl::popcount(value)) + absl::countl_zero(value);
}
