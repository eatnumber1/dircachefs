// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Compiles only with the toolchain that MODULE.bazel of the repository pins:
// its clang, its libc++ and its glibc headers. With the machine's compiler,
// which Bazel falls back to without a word, it does not.
#include <features.h>

#include <version>

#if !defined(__clang__) || __clang_major__ != 22
#error "not the pinned clang"
#endif
#ifndef _LIBCPP_VERSION
#error "not the pinned libc++"
#endif
#if __GLIBC__ != 2 || __GLIBC_MINOR__ != 41
#error "not the pinned glibc headers"
#endif

int main() { return 0; }
