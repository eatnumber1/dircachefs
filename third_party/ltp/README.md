# LTP (pinned): the fcntl and flock candidate lock tests

Why (F1131): F1131 verifies the file-lock semantics of dcfs. The locks are
kernel-local per dcfs mount (Linux v6.18 `fs/fuse/file.c`, `fuse_file_lock`),
so the semantics to check are the kernel's own POSIX, OFD and flock lock
semantics on the file system dcfs serves. LTP's `fcntl` and `flock` test
cases are the standard kernel test suite for exactly those semantics. This
pin builds every one of them as a candidate: the foreman selects among them
later (no selection here). The tests run as separate processes in a QEMU
guest through dcfs on ext4 for now, so each is a statically linked
`testonly` binary, like the other guest test programs.

Licence: LTP is GPL-2.0 (`COPYING`: "GNU GENERAL PUBLIC LICENSE Version 2,
June 1991"). It is test-only: fetched and built by Bazel, its code never
copied into this repository and never distributed. That is the same pattern
as the two rows of section 3 of `docs/licenses.md` ("Other pinned downloads
and tools"): xfstests, "test programs and scripts in the guests; never
distributed" (GPL-2.0), and pjdfstest, "test program run in the guests,
built from the fetched source" (BSD-2-Clause). Nothing of LTP is linked into
dcfs, which is what the rule allows: `docs/rules/licenses/gpl-no-linking.md`
(russ, 2026-11-01: "GPL code is fine as long as we don't link against it ...
Same goes for xfstests or any other GPL software we use"; "GPL software that
is used but not linked (xfstests, gawk, the libfuse tests) is declared in
the table too"). The pin is declared in `tools/licenses.json`
(`@@+http_archive+ltp`: GPL-2.0) although nothing of it is linked today:
`//tools:gpl_link_test` walks the table and must not pass on its silence.

What is here:

- `BUILD.ltp`: the Bazel overlay for `@ltp`. LTP's autoconf build is used
  for its `configure` only: the genrule `:configure_run` runs it once, as
  one action, in the sandbox, to produce the generated headers. `:config`
  makes them resolvable by the names the sources include them by; `:lib` is
  LTP's test library (`lib/`, the `libltp.a` of LTP's own build);
  `:pkg_config` is the pkg-config stub the configure genrule copies to
  PATH (below); the 44 `cc_binary` targets are the candidate lock tests,
  each one binary,
  statically linked (dynamically under the sanitizer configurations, like
  xfstests and pjdfstest), all `testonly`, named as LTP names them:
  `fcntl01`-`fcntl05`, `fcntl07`-`fcntl27`, `fcntl29`-`fcntl40` (38;
  `fcntl06` and `fcntl28` do not exist) and `flock01`-`flock04`, `flock06`,
  `flock07` (6; `flock05` does not exist).
- `BUILD.bazel`: exports the overlay.
- `pkg_config_stub.cc`: the pkg-config stub that `:pkg_config` builds
  (the C++-over-shell rule: a new tool is a checked C++ binary);
  `0001-pkg-config-stub.patch` adds it to the fetched tree, because the
  release tarball has no pkg-config and configure fails fatally when none
  is on the PATH (below).

What is not built, and why (the same list is in the header comment of
`BUILD.ltp`):

- The rest of `testcases/`: only the fcntl and flock candidate lock tests
  are built; the foreman selects among them.
- `libs/` (libmnl, libnuma, ...): none is needed by `lib/` or the tests.
  `configure` is told `--without-numa`, and the pkg-config stub the
  genrule puts on PATH answers no to libmnl (below); `HAVE_LIBMNL` then
  sits in `config.h` unreferenced, because no C source of `lib/` or the
  tests uses it (it is referenced only in `include/config.h.in` and
  `include/mk/config.mk.in`).
- The kernel modules, the open-posix and the tirpc testsuites:
  `--without-modules` and `--without-tirpc`; the open-posix testsuite is off
  by default.

What is changed in the fetched tree:

- `pkg_config_stub.cc` is added (MODULE.bazel's `patches`): the release
  tarball has no pkg-config, and the pre-generated configure fails fatally
  when none is on the PATH, so the overlay's `:pkg_config` cc_binary is
  built from it and the genrule copies it to the front of the PATH (above).
- `testcases/open_posix_testsuite/BUILD` is removed (MODULE.bazel's
  `patch_cmds`, the same way the tcl archive removes compat/zlib's upstream
  Bazel files): it is a plain-text build-notes document, but a file named
  `BUILD` in a package directory is parsed by Bazel as that package's build
  file, and its text is not Starlark, so `@ltp//...` would not load. No
  Makefile of the tree references it.

How the configure is run (the genrule is hermetic):

- The **release tarball** is the pin, not a git archive, because the release
  ships the pre-generated `configure` (a git archive would not); no
  autoreconf is needed. `srcs` is the targeted list of the files
  `configure` and `config.status` read, because the tree also holds
  symlinks (`ci/*.sh`, `testcases/kernel/mce-test/hwpoison`) that
  `glob(["**"])` would not copy.
- **CC** is the toolchain's clang (`@dcfs_llvm`, the same binary, sysroot
  and compiler-rt the build compiles and links with), absolute (the genrule
  copies the files `configure` reads into a scratch directory under its
  output directory and cd's there) with the flags of the toolchain's own
  `clang.cfg` (`third_party/llvm/llvm.bzl`): the sysroot, lld and
  compiler-rt, so the configure's compile and link probes use no host GCC,
  crt file or ld (the same reasoning as
  `third_party/liburing/0001-absolute-cc-for-configure.patch`). The genrule's
  `srcs` and `tools` are the files clang reads, finds and links: its
  resource directory next to the binary (`@dcfs_llvm//:include`), the
  compiler-rt it links (`@dcfs_llvm//:lib`), the sysroot it compiles against
  (`@dcfs_llvm//sysroot`) and `ld.lld`, which it finds in its own directory
  (`@dcfs_llvm//:ld`).
- **PATH** carries a stub `pkg-config` ahead of everything: the pre-generated
  configure inlines the pkg-config check and fails fatally when
  pkg-config is absent; the stub answers the version check yes and
  `--exists libmnl` no, so `have_libmnl=no` (non-fatal). The stub is a
  checked C++ `cc_binary` (`:pkg_config`, `pkg_config_stub.cc`) that the
  genrule copies from its `tools` into the configure tree's `bin/` (the
  C++-over-shell rule: a new tool is a checked C++ binary, not a program
  written and compiled in the genrule).
- **Flags**: `--host=amd64-pc-linux-gnu` (config.sub normalizes it to
  `x86_64-pc-linux-gnu`; ltp-host-cpu.m4 maps amd64 to `HOST_CPU=x86_64`,
  which the KVM linker probe, non-fatal either way, names);
  `--with-linux-version=6.18` (the guest kernel; without it configure runs
  `uname -r` and looks for `/lib/modules/<that>/build`, which the sandbox
  has not); `--without-modules --without-numa --without-tirpc` (none of the
  three is built or needed; `--without-tirpc` also skips the libtirpc
  probe); `YACC=:` (autoconf 2.72's AC_PROG_YACC substitutes an environment
  YACC without executing it; the Makefiles, which are not built, are its
  only consumers).
- The pre-generated configure's version is the literal string
  `LTP_VERSION` (AC_INIT([ltp],[LTP_VERSION]), substituted by the release
  script, not by autoconf), so `config.h`'s `PACKAGE_VERSION` is that
  literal; no C source uses it. `lib/tst_test.c` uses `LTP_VERSION` from
  `ltp-version.h`, which the genrule emits as `#define LTP_VERSION
  "20260930"`, the way `lib/gen_version.sh`'s non-git path would.

## The MAP of the candidate tests

One line per item of F1131's lock semantics: the item, the LTP test that
covers it, what the test asserts (read from its source), and the gaps LTP
does not cover (named here, not written: the foreman decides whether a gap
needs a test of this repository's own).

- **(b) F_GETLK reports the holder's `l_type` and `l_pid`** (the POSIX
  holder's pid; -1 for an OFD lock): fcntl05 (F_GETLK on an unlocked file
  expects F_UNLCK, `l_whence` SEEK_CUR, `l_start` 0, `l_len` 0, `l_pid`
  equal to its own pid); fcntl11 (a child F_GETLKs and asserts
  `l_type`/`l_whence`/`l_start`/`l_len`/`l_pid` equal to the parent's pid
  for RDLCK, WRLCK and UNLCK); fcntl14 (random parent/child overlap; the
  child asserts `l_pid` equal to the parent's pid and `l_type`); fcntl17
  (`do_test` asserts `l_type`/`l_whence`/`l_start`/`l_len`/`l_pid` for each
  held lock); fcntl19-21 (F_GETLK region checks through a child). **Gap: no
  test asserts the OFD holder's `l_pid` is -1** (fcntl34 and fcntl36 use
  OFD locks but never F_GETLK the holder pid).
- **(c) EDEADLK between two POSIX owners**: fcntl17 (three children hold
  F_WRLCK on disjoint regions, bytes 2-7, 9-14 and 17-22; child 2 does
  F_SETLKW on child 3's region while child 3 does F_SETLKW on child 1 and
  child 2's region, a circular wait; the parent expects
  `parent_wait() == EDEADLK`, and a SIGALRM after 10 s fails the test with
  "Alarm expired, deadlock not detected"). No gap recorded for this item.
- **(d) Release semantics** (POSIX locks drop at any close of any fd of the
  owner; OFD and flock only at the last close of the description; all at
  process exit): fcntl15 (the parent holds F_WRLCK on region one via
  `fd[0]` and on region two via `fd[1]`, which is a DUP of `fd[0]`, a second
  OPEN, or a FORKed child's own fd; a test child, a fork of the parent, sees
  both regions locked; the parent then closes only `fd[0]`, and in the DUP
  and OPEN cases both regions are re-lockable before `fd[1]` closes, the
  POSIX any-close rule dropping both locks at the first close, while in the
  FORK case region one is re-lockable and region two stays locked while the
  locking child lives); flock03 (a forked
  child shares the description: flock LOCK_EX|LOCK_NB is denied while the
  parent's lock is held, flock(LOCK_UN) on the shared fd unlocks, and
  re-acquire succeeds). **Gaps: no test directly asserts that an OFD or
  flock lock survives the close of one fd of the description and drops at
  the last close** (flock04 comes close but never re-acquires after the
  last close); **no test asserts release at process exit**.
- **flock and OFD exclusion**: flock01 (the basic operation the exclusion
  tests build on: LOCK_SH, LOCK_UN and LOCK_EX on one description each
  succeed, `flock()` returns 0); flock02 (LOCK_EX|LOCK_NB from a second
  description fails with EWOULDBLOCK; also EBADF, and EINVAL for LOCK_NB
  alone and for LOCK_SH|LOCK_EX); flock04 (the parent holds LOCK_SH or
  LOCK_EX; forked children: a new description's LOCK_SH|LOCK_NB passes only
  under a shared lock, LOCK_EX|LOCK_NB is always denied); flock06 (two
  opens in one process: the second LOCK_EX|LOCK_NB is denied, LOCK_UN on
  the first, re-acquire); flock07 (a blocking flock is EINTR by SIGUSR1;
  needs root); fcntl22 (F_SETLK fails with EAGAIN/EWOULDBLOCK between
  processes); fcntl34 (multi-thread F_OFD_SETLKW data integrity); fcntl36
  (OFD versus POSIX F_SETLKW between threads). **Gap: OFD exclusion is
  exercised only within one process (threads); no test asserts OFD
  exclusion between two separate processes.**

The non-lock candidates are built anyway (the foreman selects later):
fcntl01 (F_DUPFD plus F_GETFL/F_SETFL O_NDELAY/O_APPEND), fcntl02 (F_DUPFD
minimum fd), fcntl03 (F_GETFD), fcntl04 (F_GETFL access mode), fcntl07
(F_SETFD/F_GETFD CLOEXEC across exec; the child execs its own binary by
name through PATH, so the guest must put the binary's directory on PATH),
fcntl08 (F_SETFL O_NDELAY|O_APPEND|O_NONBLOCK), fcntl09 and fcntl10 (basic
F_SETLK/F_SETLKW), fcntl12 (F_DUPFD EMFILE), fcntl13 and fcntl18 (error
cases EFAULT/EINVAL/EBADF; fcntl18 needs root), fcntl23-27 (F_SETLEASE/
F_GETLEASE leases, not POSIX or OFD locks; fcntl27 expects EAGAIN;
fcntl32 and fcntl33 are leases too, and fcntl33 writes
`/proc/sys/fs/lease-break-time` and needs SIGIO), fcntl29
(F_DUPFD_CLOEXEC), fcntl30/35/37 (F_GET/SETPIPE_SZ; fcntl35 needs root,
fcntl37 drops CAP_SYS_RESOURCE), fcntl31 (F_GETOWN/F_SETOWN_EX signal
ownership), fcntl38 and fcntl39 (F_NOTIFY/F_SETSIG dnotify; they TCONF
without CONFIG_DNOTIFY=y), fcntl40 (F_CREATED_QUERY, needs kernel 6.12 or
newer; the guest is 6.18).

## Pin

Declared in `MODULE.bazel` (`http_archive` `ltp`).

- **Tag** `20260930` of `github.com/linux-test-project/ltp` (the tag's
  commit is `2279d708c817db657611a30c427c7d06c4360049`).
- **URL** `https://github.com/linux-test-project/ltp/releases/download/20260930/ltp-full-20260930.tar.xz`
  (the full release tarball, not the git archive: it ships the pre-generated
  `configure`).
- **Integrity** `sha256-uYN0gRNPpuq86RwvulfZZpX4E2BGj4PhHmmCWErU0p0=` (as in
  `MODULE.bazel`); the hex sha256 is
  `b9837481134fa6eabce91c2fba57d96695f81360468f83e11e6982584ad4d29d`.
- **How the sha256 was obtained** the GitHub release asset downloaded and
  `sha256sum`ed on 2026-11-29; it matches the release's own `.sha256`
  asset. Bazel verifies it on every fetch.

## Updating the pin

1. Pick a newer tag and set `url`, `strip_prefix` and the comment above the
   `http_archive` in `MODULE.bazel`.
2. Download the archive, hash it (`sha256sum`, then base64 for `integrity`)
   and set `integrity`.
3. In this file's "Pin" section, set the tag, the tag's commit id, the URL,
   both forms of the hash and the date.
4. Build with `bazel build @ltp//...`. A new tag may change the files
   `configure` reads (compare them with the genrule's `srcs`), the tests'
   copts (compare them with the two Makefiles), and which `.c` files exist
   (the `_FCNTL_TESTS` and `_FLOCK_TESTS` lists).
5. If the candidate set changes, read the new tests and update the MAP.
