// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Fixture of //tools/dedup:report_test: a function of copied_one.cc with other
// names and other numbers.
#include "tools/dedup/testdata/copied.h"

int EvenSquares(int last) {
  int sum = 0;
  for (int k = 1; k < last; ++k) {
    if (k % 2 == 1) sum += k * k;
  }
  return sum;
}
