# LTP (pinned): the fcntl and flock lock cases

Why (F1131): F1131 verifies the file-lock semantics of dcfs. The locks are
kernel-local per dcfs mount (Linux v6.18 `fs/fuse/file.c`, `fuse_file_lock`),
so the semantics to check are the kernel's own POSIX, OFD and flock lock
semantics on the file system dcfs serves. LTP's `fcntl` and `flock` test
cases are the standard kernel test suite for exactly those semantics. This
pin builds the 29 of the 44 candidates whose asserts are about lock calls
(the MAP table below classifies each from its source: 29 LOCK, 15 OUT OF
SCOPE); the verdicts are recorded, not judged (the guest runner's header),
and F1131's catalogue is the foreman's. The tests run as separate processes
in a QEMU guest through dcfs on ext4 for now, so each is a statically
linked `testonly` binary, like the other guest test programs.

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
  `//third_party/ltp:pkg_config` is the stub the configure genrule copies to
  PATH (below); the 29 `cc_binary` targets are the lock cases of the MAP
  table (below), each one binary, statically linked (dynamically under the
  sanitizer configurations, like xfstests and pjdfstest), all `testonly`,
  named as LTP names them: `fcntl05`, `fcntl09`-`fcntl11`, `fcntl13`-
  `fcntl27`, `fcntl32`, `fcntl33`, `fcntl34`, `fcntl36` (23) and `flock01`-
  `flock04`, `flock06`, `flock07` (6).
- `BUILD.bazel`: `:lock_cases_build_test` builds all lock-case binaries
  through `@ltp//:lock_cases`, so `bazel test //...` checks the overlay
  without executing LTP on the host. It also exports the overlay and
  builds the test-only in-tree
  `:pkg_config` tool from `pkg_config_stub.cc`. The release tarball has no
  pkg-config and configure fails fatally when none is on PATH (below).
  The stub is not covered by the repository's clang-tidy or format checks.

What is not built, and why (the same list is in the header comment of
`BUILD.ltp`):

- The rest of `testcases/`: only the 29 lock cases of the MAP table are
  built; the 15 non-lock candidates are listed out of scope there.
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
  C++ `cc_binary` (`//third_party/ltp:pkg_config`) that the
  genrule copies from its `tools` into the configure tree's `bin/` (the
  C++-over-shell rule: a new tool is a C++ binary, not a program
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

## The MAP of the lock cases

The 44 fcntl and flock candidates at the pin's tag 20260930, classified
from each case's source: the LOCK cases are built and run by
`//test/qemu:ltp_locks_test_ext4`; the OUT OF SCOPE cases are listed here,
not built (a fcntl case whose asserts are not about lock calls). The
verdicts are recorded, not judged (the guest runner's header): F1131's
catalogue is the foreman's.

| Case | Verdict | Why |
|---|---|---|
| fcntl01 | OUT OF SCOPE | F_DUPFD, plus F_GETFL/F_SETFL O_NDELAY/O_APPEND |
| fcntl02 | OUT OF SCOPE | F_DUPFD to the minimum fd |
| fcntl03 | OUT OF SCOPE | F_GETFD |
| fcntl04 | OUT OF SCOPE | F_GETFL access mode |
| fcntl05 | LOCK | F_GETLK on an unlocked file: F_UNLCK, its own pid |
| fcntl07 | OUT OF SCOPE | F_SETFD/F_GETFD CLOEXEC across exec |
| fcntl08 | OUT OF SCOPE | F_SETFL O_NDELAY\|O_APPEND\|O_NONBLOCK |
| fcntl09 | LOCK | basic F_SETLK |
| fcntl10 | LOCK | basic F_SETLKW |
| fcntl11 | LOCK | a child F_GETLKs: l_type and l_pid for RDLCK, WRLCK, UNLCK |
| fcntl12 | OUT OF SCOPE | F_DUPFD EMFILE |
| fcntl13 | LOCK | F_SETLK/F_GETLK error returns EFAULT/EINVAL/EBADF |
| fcntl14 | LOCK | random parent/child overlap; the child asserts l_pid/l_type |
| fcntl15 | LOCK | POSIX release: a parent's close drops its locks, not a child's independently held lock |
| fcntl16 | LOCK | blocking F_SETLKW; the parent is signalled on lock change |
| fcntl17 | LOCK | l_type/l_pid per held lock; the EDEADLK circular wait |
| fcntl18 | LOCK | F_GETLK EFAULT (blocks 1-2); LTP/musl: block 3 SIGSEGVs on native ext4 as well as through dcfs (capture=docs/plan/notes/F1131/captures/ltp-fcntl18-native.log) |
| fcntl19 | LOCK | F_GETLK region checks around a write lock, through a child |
| fcntl20 | LOCK | F_GETLK region checks around a read lock, through a child |
| fcntl21 | LOCK | F_GETLK changing lock sections around a read lock, through a child |
| fcntl22 | LOCK | F_SETLK fails with EAGAIN while another process holds the lock |
| fcntl23 | LOCK | F_SETLEASE/F_GETLEASE read lease (F_RDLCK); leases are locks (fs/locks.c:fcntl_setlease, __break_lease (Linux v7.3-rc7)) |
| fcntl24 | LOCK | F_SETLEASE/F_GETLEASE write lease (F_WRLCK) |
| fcntl25 | LOCK | F_SETLEASE/F_GETLEASE write lease (F_WRLCK) |
| fcntl26 | LOCK | F_SETLEASE/F_GETLEASE write lease (F_WRLCK) |
| fcntl27 | LOCK | F_SETLEASE F_RDLCK expects EAGAIN while the file is open |
| fcntl29 | OUT OF SCOPE | F_DUPFD_CLOEXEC |
| fcntl30 | OUT OF SCOPE | F_GETPIPE_SZ/F_SETPIPE_SZ |
| fcntl31 | OUT OF SCOPE | F_GETOWN/F_SETOWN_EX signal ownership |
| fcntl32 | LOCK | F_SETLEASE: a write lease only with no other open fd |
| fcntl33 | LOCK | F_SETLEASE; SIGIO on lease break; writes /proc/sys/fs/lease-break-time |
| fcntl34 | LOCK | multi-thread F_OFD_SETLKW data integrity |
| fcntl35 | OUT OF SCOPE | F_SETPIPE_SZ (needs root) |
| fcntl36 | LOCK | OFD versus POSIX F_SETLKW between threads |
| fcntl37 | OUT OF SCOPE | F_SETPIPE_SZ dropping CAP_SYS_RESOURCE |
| fcntl38 | OUT OF SCOPE | F_SETSIG/F_NOTIFY DN_ATTRIB dnotify; TCONF without CONFIG_DNOTIFY=y |
| fcntl39 | OUT OF SCOPE | F_SETSIG/F_NOTIFY DN_RENAME dnotify; TCONF without CONFIG_DNOTIFY=y |
| fcntl40 | OUT OF SCOPE | F_CREATED_QUERY |
| flock01 | LOCK | LOCK_SH, LOCK_UN and LOCK_EX on one description each |
| flock02 | LOCK | LOCK_EX\|LOCK_NB from a second description: EWOULDBLOCK, EBADF, EINVAL |
| flock03 | LOCK | shared description: denied while held, unlock, re-acquire |
| flock04 | LOCK | children: LOCK_SH\|LOCK_NB only under a shared lock; LOCK_EX\|LOCK_NB always denied |
| flock06 | LOCK | two opens in one process: the second LOCK_EX\|LOCK_NB is denied |
| flock07 | LOCK | a blocking flock is EINTR by SIGUSR1 (needs root) |

The lock cases assert F1131's lock semantics, one line per item: the item,
the LTP test that covers it, what the test asserts (read from its source),
and the gaps LTP does not cover (named here, not written: the foreman
decides whether a gap needs a test of this repository's own).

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
  process exit): fcntl15 (`testcases/kernel/syscalls/fcntl/fcntl15.c`:
  `run_test`, `lock_region_two`, `do_test` at tag 20260930: the parent
  holds F_WRLCK on region one via `fd[0]`. In DUP and OPEN it also holds
  region two via `fd[1]`, a duplicate or a separate open. In FORK the
  parent holds only region one; a forked child opens the file independently
  and holds region two. A separate test child, a fork of the parent, sees
  both regions locked; the parent then closes only `fd[0]`, and in the DUP
  and OPEN cases both regions are re-lockable before `fd[1]` closes, the
  POSIX any-close rule dropping both locks at the first close, while in the
  FORK case region one is re-lockable and region two stays locked while the
  locking child lives); flock03 (a forked
  child shares the description: flock LOCK_EX|LOCK_NB is denied while the
  parent's lock is held, flock(LOCK_UN) on the shared fd unlocks, and
  re-acquire succeeds). **Gaps: no test directly asserts that an OFD or
  flock lock survives the close of one fd of the description and drops at
  the last close**; **no test asserts release at process exit**.
- **flock and OFD exclusion**: flock01 (the basic operation the exclusion
  tests build on: LOCK_SH, LOCK_UN and LOCK_EX on one description each
  succeed, `flock()` returns 0); flock02 (LOCK_EX|LOCK_NB from a second
  description fails with EWOULDBLOCK; also EBADF, and EINVAL for LOCK_NB
  alone and for LOCK_SH|LOCK_EX); flock04
  (`testcases/kernel/syscalls/flock/flock04.c`: `verify_flock`, `child`
  at tag 20260930: the parent holds LOCK_SH or
  LOCK_EX; forked children: a new description's LOCK_SH|LOCK_NB passes only
  under a shared lock, LOCK_EX|LOCK_NB is always denied); flock06 (two
  opens in one process: the second LOCK_EX|LOCK_NB is denied, LOCK_UN on
  the first, re-acquire); flock07 (a blocking flock is EINTR by SIGUSR1;
  needs root); fcntl22 (F_SETLK fails with EAGAIN/EWOULDBLOCK between
  processes); fcntl34 (multi-thread F_OFD_SETLKW data integrity); fcntl36
  (OFD versus POSIX F_SETLKW between threads). **Gap: OFD exclusion is
  exercised only within one process (threads); no test asserts OFD
  exclusion between two separate processes.**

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
