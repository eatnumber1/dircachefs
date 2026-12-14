// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A program that fails, for a test that puts it first on PATH under another
// tool's name (trim_disk_cache_test, as sort). Its own binary, not a link to
// false(1): where false is a multicall binary (busybox, uutils coreutils) a
// link named sort would run the real sort.
int main() { return 1; }
