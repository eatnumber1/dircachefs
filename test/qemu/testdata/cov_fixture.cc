// A known-covered and a known-uncovered function, for
// //test/qemu:coverage_pipeline_test: the lcov the pipeline writes must show
// Covered() with hits and Uncovered() with none.
#include <cstdio>

#include "test/qemu/testdata/testonly/cov_left_out.h"

extern "C" int Covered(int x);
extern "C" int Covered(int x) { return x + 1; }

extern "C" int Uncovered(int x);
extern "C" int Uncovered(int x) { return x - 1; }

int main() {
  std::printf("%d\n", LeftOut(Covered(1)));
  return 0;
}
