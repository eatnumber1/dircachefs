// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The pkg-config stub of the LTP pin (third_party/ltp/BUILD.ltp): the
// genrule :configure_run copies this binary to the front of the PATH of
// the tree in which it runs configure, so LTP's pre-generated configure
// finds a pkg-config at all. It answers the version check
// (--atleast-pkgconfig-version) yes and everything else (--exists libmnl)
// no, so have_libmnl=no; no C source of lib/ or the tests uses libmnl, so
// the answer costs nothing. The C++-over-shell rule: a new tool is a
// C++ binary, not a program written and compiled in the genrule.

#include <cstring>

int main(int argc, char **argv) {
  if (argc > 1 && std::strcmp(argv[1], "--atleast-pkgconfig-version") == 0) {
    return 0;
  }
  return 1;
}
