/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * The ASan runtime's default options of an xfstests helper program: no leak
 * check at exit (BUILD.bazel, "no_leak_check" says why). The runtime calls
 * this function at start-up when the program defines it; the options of
 * ASAN_OPTIONS come after these.
 */
const char *__asan_default_options(void);
const char *__asan_default_options(void) { return "detect_leaks=0"; }
