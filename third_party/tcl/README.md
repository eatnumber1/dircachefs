# Tcl 8.6.18 (pinned), for SQLite's test fixture

Why (F279, `docs/plan/notes/sqlite-testfixture-design-2026-10-31.md`): SQLite's
own test suite is Tcl scripts run by `testfixture`, a Tcl application. It needs
Tcl 8.5 or later (`main.mk`'s `has_tclsh85`) with threads, and `tclsh` for
generating SQLite's sources (`third_party/sqlite_src`). Our test binaries are
statically linked glibc programs, and a distribution's `libtcl` is a shared
library, so Tcl is built here from its canonical source.

The pin: `tcl8.6.18-src.tar.gz` from sourceforge's release mirror
(tcl-lang.org names 8.6.18, May 11 2026, as the latest 8.6 release). Neither
site publishes a checksum for the tarball, so the sha256 in `MODULE.bazel` is
our own measurement of a fetch on 2026-10-31.

What is here:

- `BUILD.tcl`: the overlay for `@tcl`. The autoconf build is not used.
  `:tcl` (static library) and `:tclsh`, `testonly`, statically linked (dynamic
  under a sanitizer, like pjdfstest). Threads on; shared-library loading off
  (`tclLoadNone.c`); Tcl's own copy of zlib (`compat/zlib`).
- `sources.bzl`: the sources and the compile definitions, from `unix/Makefile.in`'s
  object lists and a `configure --enable-threads --disable-shared
  --disable-load` run on Linux with glibc. `lists_test` compares the sources
  with the pinned `Makefile.in`.
- `tclsh_test`: the built `tclsh` runs, is the pinned version, threaded,
  has zlib and its script library, and is static.

A static `tclsh` finds its script library through `TCL_LIBRARY` (the directory
of `library/init.tcl`); the tests and the guest set it.

## Regenerating the lists

On a re-pin, extract the tarball into an empty directory, run
`unix/configure --enable-threads --disable-shared --disable-load` in another,
copy the object lists of `unix/Makefile.in` (`GENERIC_OBJS`, `OO_OBJS`,
`TOMMATH_OBJS`, `UNIX_OBJS`, `NOTIFY_OBJS`) into `TCL_SRCS` and `AC_FLAGS` into
`TCL_DEFS` (less `PACKAGE_*`, `STATIC_BUILD`, `TCL_SHLIB_EXT`, `NDEBUG`,
`MODULE_SCOPE`, `HAVE_ZLIB`, `TCL_CFG_OPTIMIZED`, `STDC_HEADERS`, which
`BUILD.tcl` sets). `lists_test` fails until the sources match.

## What is left out

Tk, the bundled packages (`pkgs/`: itcl, tdbc, thread, and their own SQLite
binding), the test commands (`tclTest*.c`), the shared library and its stubs,
and loading of shared libraries. SQLite's fixture needs none of them.
