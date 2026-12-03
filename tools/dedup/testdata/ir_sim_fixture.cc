// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Fixture of //tools/dedup:ir_sim_test: two functions with the same logic
// under different names, local names and loop spellings, and one unrelated
// function. Compiled alone, no includes, so the IR holds only these three.

extern "C" long SumScaled(const int *values, long count, int scale) {
  long total = 0;
  for (long i = 0; i < count; ++i) {
    total += static_cast<long>(values[i]) * scale;
  }
  return total;
}

extern "C" long AccumulateWeighted(const int *items, long n, int weight) {
  long acc = 0;
  long k = 0;
  while (k < n) {
    long term = static_cast<long>(items[k]) * weight;
    acc += term;
    ++k;
  }
  return acc;
}

extern "C" unsigned Scramble(unsigned a, unsigned b) {
  a ^= a >> 16;
  a *= 0x45d9f3bu;
  b = (b << 7) | (b >> 25);
  return a - b;
}
