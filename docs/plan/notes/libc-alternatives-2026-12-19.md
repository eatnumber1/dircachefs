# Alternatives to glibc's libc.a (LGPL) for dcfs

Researched by: Sonnet 5.5 (2026-12-19)

Question (russ, 2026-12-19): "evaluate alternative libc implementations, so
we can get rid of the LGPL glibc. llvm-libc seems a potentially good
candidate."

Nothing was built or run. Repo claims are `file:line` at main `22be9b4ea`
(lane-107). Web claims carry the URL and "read 2026-12-19". Statements
marked **unverified** were not checked. Two evidence caveats:

- The symbol lists below come from `nm -D -u` of an **existing, older build**
  of `//dcfs:main` in another output base (file dated Dec 7; it still links
  libfuse and libnuma, so its list is a superset of what dcfs needs after
  F440). It is a measured input, not a measurement of main today.
- llvm-libc "has X" below means "X is a listed entrypoint in
  `libc/config/linux/<arch>/entrypoints.txt`". It does not mean X is complete
  or correct. Several web fetches (gnu.org, libc.llvm.org pages 404) failed;
  the LGPL text was read from `/usr/share/common-licenses/LGPL-2.1`.

## Summary

1. **Cheapest fix: stop shipping the static glibc.** `//dcfs:main` is already
   dynamic against the host's glibc, and the ledger already says dynamic LGPL is
   not a violation
   (`docs/rules/licenses/gpl-no-linking.md:rule-gpl-no-linking`). Only
   `main_static` and three helpers are static. `main_static` exists for the QEMU
   initramfs, which has no loader (`dcfs/BUILD.bazel:main_static`), and for the
   README's "easiest to install" line (`README.md:building`). The tests can keep
   a static dcfs only if it has a non-LGPL libc, or run dcfs dynamically in the
   guest, which `qemu_cc_test.bzl` and `mkinitramfs.sh` already do under
   ASan/UBSan (`test/qemu/BUILD.bazel:sanitizer`). So a "ship `main`, stop
   shipping `main_static`" change closes F438 for the shipped binaries at
   near-zero cost, plus a guest-side decision for the test binaries.
2. **llvm-libc cannot serve dcfs today.** Against current main it still lacks
   `setfsuid`, `setfsgid`, `pthread_attr_setsigmask_np`, `strerrorname_np`,
   `name_to_handle_at`/`open_by_handle_at`, `signalfd`, `removexattr`,
   `fremovexattr`, `posix_spawnp`, `pthread_cancel` and `regcomp` (the last
   only experimental). Some of these (the `_np` ones, the fsuid pair) are
   used by dcfs's own wrappers. It has no dynamic loading, and static-PIE
   self-relocation was not found. Its libc++ support is real but young
   (83.5% of libc++'s tests pass as of April 2026, filesystem, locale and
   wide chars missing).
3. **musl is the realistic static replacement.** MIT, mature, x86-64 and
   aarch64, static by design. dcfs needs two glibc-only calls
   (`pthread_attr_setsigmask_np`, `strerrorname_np`) that musl lacks, and a
   `pwrite`-with-`O_APPEND` behaviour already seen in this repo's tests. Its
   allocator is slow under threads. A musl port is days to weeks of work, a
   llvm-libc port months and upstream-dependent. Both need a second libc in
   the Bazel toolchain.
4. **Ranked recommendation** is at the end.

## 1. What dcfs needs from a libc

### Where each binary stands

- `//dcfs:main`: dynamic; `NEEDED` libm, libc, ld-linux (`readelf -d` of the old
  build). The old build needs `GLIBC_2.38` (`nm -D -u`), so it will not run on a
  Debian 12 host (glibc 2.36). The build links the sysroot's glibc 2.41 headers
  (`docs/licenses.md:how-dcfs-is-linked-evidence`,
  `third_party/llvm/README.md:pin`).
- `//dcfs:main_static`: `fully_static_link`, sysroot `libc.a`
  (`dcfs/BUILD.bazel:main_static`,
  `docs/licenses.md:how-dcfs-is-linked-evidence`). The ledger rows:
  `tools/licenses_violations.txt` lines for `main_static`, `pressure_probe`,
  `handle_helper`, `casefold_helper` (glibc, F438).
  `docs/licenses.md:1-linked-into-the-dcfs-binaries` says "five other fully
  static shipped binaries"; the ledger has three. Not reconciled here.
- There is no separate `mount.dcfs` binary: `dcfs` is the mount helper, reached
  by symlinks `/sbin/mount.dcfs`, `mount.fuse.dcfs`, `umount.fuse.dcfs`
  (`README.md:building`;
  `dcfs/main.cc:MountHelperMain,UmountHelperMain,UsageError`).
- Test and tool binaries: many `fully_static_link` cc_binaries
  (`rg fully_static_link` over `tools/BUILD.bazel`, `test/qemu/BUILD.bazel`,
  `bench/`, `third_party/pynfs`, `third_party/linux`). They are not all shipped.
  The ledger covers only the `SHIPPED_BINARIES` list
  (`tools/BUILD.bazel:SHIPPED_BINARIES`).

### What the code asks for (measured from sources and the old binary)

The old `main` imports 378 distinct dynamic symbols (373 after folding `*64`,
`__isoc23_*` aliases). Grouped:

| Need | Evidence in repo |
|---|---|
| Plain syscall wrappers: `openat`, `statx`, `getdents64` via `syscall()`, `renameat2`, `copy_file_range`, `fallocate`, xattr family, `fsync`, `fdatasync`, `syncfs`, `utimensat`, `mount`/`umount2`, `unshare`, `setns`, `open_tree`, `move_mount`, `mount_setattr`, `name_to_handle_at`, `open_by_handle_at`, `pidfd_*`, `signalfd`, `inotify_*`, `prctl`, `capget/capset`, `sched_setaffinity`, `flock`, `fcntl` | `dcfs/syscalls.cc:fsuid,pidfd_open,pidfd_getfd,getdents64`; `dcfs/syscalls_process.cc:clone3` (`clone3` via `syscall`); `dcfs/syscalls_flock.cc` |
| **Per-thread fs credentials**: `setfsuid`/`setfsgid` as raw per-thread syscalls | `dcfs/syscalls.cc:fsuid` |
| `setresuid`/`setresgid` after fork | `dcfs/subprocess.cc:SetIdentity` |
| Threads: `pthread_create` with a start-blocked signal mask, `pthread_join`, `pthread_sigmask`, `pthread_kill`, mutex/condvar (Abseil and libc++) | `dcfs/syscalls.cc:pthread_create` |
| glibc-only (`_np`) APIs: `pthread_attr_setsigmask_np`, `strerrorname_np`, `posix_spawn_file_actions_addchdir_np` | `dcfs/syscalls.cc:pthread_create`; `dcfs/errno.cc:ErrnoToErrorName,NameToErrnoTable`; `dcfs/dir_cache_fs.cc:ErrnoName`; `dcfs/syscalls_process.cc:posix_spawn` |
| `posix_spawn` and file actions, `fork`, `execve`, `waitid` | `dcfs/syscalls_process.*` |
| `syslog` (`openlog`, `vsyslog`) | `dcfs/syslog_sink.cc`; 9 files |
| `localtime_r` (reads `/etc/localtime` on first call) | `dcfs/syslog_sink.h:localtime_r` |
| stdio, `iostream` (two non-test files: `dcfs/main.cc:iostream`, `dcfs/fsck.cc`), `<filesystem>` and `std::regex` in 6 and 3 files | greps over `dcfs/` |
| Name service: **none**. No `getpw*`, `getgr*`, `getaddrinfo` in `dcfs/`, `tools/`, `test/`, `bench/` (the old binary imports `getaddrinfo` from libfuse, which F440 drops) | grep, 0 hits |
| `dlopen`: not called by dcfs. SQLite's default build links `-lpthread -ldl` and enables extension loading (no `SQLITE_OMIT_LOAD_EXTENSION` in the BCR `BUILD.bazel`) | `external/sqlite3+/BUILD.bazel` in the output base |
| SQLite VFS: `open`, `pread`, `pwrite`, `fcntl` (F_SETLK locks), `fsync`/`fdatasync`, `mmap`/`mremap`/`munmap`, `getcwd`, `readlink`, `fstat`, `unlink`, `geteuid`, `getpid`, `localtime_r` (date functions) | **unverified** by source here; standard for SQLite's `os_unix.c`. dcfs uses WAL, `synchronous=NORMAL`/`FULL` (`dcfs/sqlite.cc:Transaction,ApplyOpenPragmas`) |
| Abseil: `futex` via `syscall()`, `sched_yield`, `sched_getaffinity`/`sysconf`, `getauxval` (vdso), `dl_iterate_phdr` (symbolizer), `clock_gettime`, `mmap` (arena), time zones read `/usr/share/zoneinfo` by `fopen` | dcfs uses `absl/log`, `absl/time`, `absl/synchronization`, `absl/random`, `absl/flags` (include counts over `dcfs/`). The libc calls are Abseil's; **unverified** at its source |
| libc++: pthreads (mutex, condvar, `pthread_key`, once), `<filesystem>` (statx, `readdir`), locale and wide-char functions (`*_l`) | the old binary imports `iswalpha_l`, `towlower_l`, `wcscoll_l`, `nl_langinfo`, `__ctype_b_loc` |
| `malloc`, `posix_memalign`, `aligned_alloc` | old binary imports `posix_memalign` |
| Startup: `__libc_start_main`, `__cxa_atexit`, `__tls_get_addr` (TLS), `__register_frame_info` and `__deregister_frame_info` (unwinding), `getauxval` | old binary |
| No `dlopen`, no NSS, no `setlocale` calls in dcfs | greps, 0 hits |

Not required: DNS, NSS, iconv in dcfs itself (libfuse, being removed, is the
only importer of `getaddrinfo`; the old binary imports `iconv` too, which
comes from libc++ or libfuse, **unverified which**). io_uring and coroutines
later (russ): liburing's calls are raw syscalls plus `mmap`
(`@liburing` MIT, `docs/licenses.md:1-linked-into-the-dcfs-binaries`).

## 2. The candidates

### 2.1 llvm-libc (Apache-2.0 WITH LLVM-exception, same as libc++)

Licence: `libc/LICENSE.TXT`; `dlopen.cpp` header "Apache License v2.0 with LLVM
Exceptions"
(https://raw.githubusercontent.com/llvm/llvm-project/main/libc/src/dlfcn/dlopen.cpp,
read 2026-12-19). Already inside our toolchain's licence set
(`docs/licenses.md:1-linked-into-the-dcfs-binaries`).

**Status as stated by the project.** "Actively used in production" for
"static-linked Linux servers and containers on x86-64 and AArch64", with
the caveat that "programs that need the full standard library may not compile
yet"; libc++ "uses LLVM-libc directly through the Hand-in-Hand integration"
(https://libc.llvm.org/index.html, read 2026-12-19). Hand-in-Hand is only
`from_chars` for float, not libc++ running on llvm-libc
(`libc/docs/hand_in_hand.rst` in llvm-raw 22.1.8). The full-build page: "The
LLVM libc is missing many critical functions needed to build non-trivial
applications" and "Because the libc does not yet support dynamic linking,
the -static parameter is [needed]"
(https://libc.llvm.org/full_host_build.html, read 2026-12-19; same sentence
at `libc/docs/full_host_build.rst:199` in the pinned 22.1.8 source).
Linux architectures in production: x86-64, AArch64, RISC-V
(https://libc.llvm.org/platform_support.html, read 2026-12-19).

**Header coverage** (https://libc.llvm.org/headers/index.html, read 2026-12-19):
`pthread.h` 83.4% (missing `pthread_cancel`, `setcancelstate`,
`mutex_consistent`), `dlfcn.h` 0/6 functions, `locale.h` 96%, `stdio.h` 91.6%,
`signal.h` 63% of functions, `spawn.h` 26% (no `addchdir` actions), `pwd.h`
complete. `dlopen` is a stub:
`LLVM_LIBC_FUNCTION(void *, dlopen, (const char *, int)) {` `return nullptr; }`
(dlopen.cpp, read 2026-12-19).

**Measured against dcfs's old `main` import list.** I diffed the 373
folded symbol names against the entrypoint lists (Linux, full-build entries,
experimental-only entries counted separately):

| Source | Missing of 373 (excluding `__*`, `gnu_dev_*`, `*_l`) |
|---|---|
| LLVM 22.1.8 (our pin; llvm-raw, `config/linux/x86_64/entrypoints.txt`) | 131 |
| LLVM 23.1.8 (latest release, 2026-12-15 per https://github.com/llvm/llvm-project/releases, read 2026-12-19) | 85 |
| main (raw.githubusercontent.com `main`, read 2026-12-19) | 28 |

The 28 still missing on main, x86-64:
`freeaddrinfo gai_strerror getaddrinfo get_nprocs_conf iconv`
`iconv_close iconv_open name_to_handle_at open_by_handle_at`
`posix_spawnp pthread_cancel pthread_setcancelstate`
`pwritev64v2 regcomp regexec regfree removexattr fremovexattr`
`setfsgid setfsuid setresgid setresuid setreuid setuid`
`signalfd strerrordesc_np strerrorname_np vmsplice`. Of these, `getaddrinfo`,
`regcomp` family and `setres*`/`setuid` exist but only as **experimental**
entrypoints. aarch64 adds the locale functions (`setlocale`, `localtime_r`,
`strftime_l`, wide `wcsto*`) that x86-64 has
(`libc/config/linux/aarch64/entrypoints.txt`, main). The libc++-pulled `*_l` and
`__ctype_*` names were excluded from the diff, so the count is a lower bound on
libc++'s needs.

What must be added or worked around for dcfs specifically:

- `setfsuid`/`setfsgid`: absent. They are one-line raw syscalls; dcfs can
  call `syscall(SYS_setfsuid, ...)` (`syscall` is present on main), but that
  is a change in `//dcfs:syscalls`, which russ's rule already routes all
  calls through.
- `pthread_attr_setsigmask_np` is glibc-only; `dcfs/syscalls.cc:pthread_create`
  needs a different mechanism on any other libc (block signals in the parent
  around `pthread_create`, then restore, or `clone3` ourselves). That is a
  design change to a race-sensitive spot, not a shim (hold with the protocol
  reviewer).
- `strerrorname_np`: the errno name tables in
  `dcfs/errno.cc:ErrnoToErrorName,NameToErrnoTable` would need a table of our
  own. Small.
- `name_to_handle_at`/`open_by_handle_at`: `syscall()` wrappers. dcfs's
  identity model depends on them (`dcfs/syscalls.cc` list above).

**Threads.** The `libc/src/pthread` directory on main has `create`, `join`,
`mutex_*`, `cond_*`, `rwlock_*`, `key_*`, `once`, barriers. `pthread_cond_*` was
added to the full-build list only in April 2026 (PR #193840, via the search
listing https://lists.llvm.org/pipermail/libc-commits/2026-April/058242.html,
read 2026-12-19); in 22.1.8 `pthread_cond_*` is **not** an entrypoint (diff
above). A September 2026 PR makes joining the main thread possible
(https://lists.llvm.org/pipermail/libc-commits/2026-September/065067.html,
snippet only; merge **unverified**).

**libc++ on llvm-libc.** A forum thread by an LLVM contributor
(https://discourse.llvm.org/t/building-libcxx-with-llvms-libc/90657,
read 2026-12-19, posts of 24-27 April 2026) reports 11,370 libc++ tests:
9,499 pass (83.5%), 1,691 unsupported, 16 fail (thread condvars,
syncstream, locale, futures, jthread, `hardware_concurrency`,
`sleep_for` with signals). Blockers it lists: no filesystem, wide
characters, localization, gamma functions; an open TLS-teardown race between
libc and libc++ (issue #194029); upstream cache
`libcxx/cmake/caches/Generic-llvm-libc.cmake` "currently passes everything"
as claimed by a participant (the summarizing fetch tool's words; **second
hand**). dcfs uses `<filesystem>` in 6 files, so that gap is direct.

**Dynamic loader and static PIE.** None: "the libc does not yet support
dynamic linking" (above). `startup/linux/do_start.cpp` (22.1.8 and main)
handles only IRELATIVE relocations for ifuncs; no `R_X86_64_RELATIVE`
processing was found by grep, so a static-PIE binary would not
self-relocate (**unverified by a test**). dcfs's `main_static` is a plain
`fully_static_link`; `main` is a PIE, which stays dynamic on glibc.

**Sanitizers.** F435 asked for ASan and MSan against llvm-libc and says
done; **its measured result is not in the row**
(`docs/plan/followups/F435.tsv`: "outcome drives F438 (unsure)"). Sanitizer
runtimes interpose libc; support on llvm-libc is **unverified**. dcfs's
ASan/UBSan runs are already dynamic-glibc because glibc "cannot be fully
statically linked with ASan" (`test/qemu/BUILD.bazel:sanitizer`).

**Malloc.** On the pinned source, `libc/CMakeLists.txt:334` makes Scudo
(`LLVM_LIBC_INCLUDE_SCUDO`, default OFF) the allocator, requiring
compiler-rt; "Disabling COMPILER_RT_BUILD_SANITIZERS will produce a libc
without malloc/free" (same file, lines 336-341). Without it the libc's
`malloc` is a basic freelist (`libc/src/stdlib/`, **unverified** in detail).

### 2.2 musl (MIT)

- Licence MIT (musl `COPYRIGHT`, **unverified: fetch timed out**; "MIT" per
  `docs/plan` mentions is not a source). Latest `VERSION` file on master: 1.2.6
  (https://git.musl-libc.org/cgit/musl/plain/VERSION, read 2026-12-19). The
  repo's guests already run musl 1.2.6-r3 (Alpine), so dcfs's *tests* have run
  on musl (`docs/plan/followups/F1356.tsv`,
  `third_party/xfstests/README.md:xfstests-pinned-fsstress-fsx-replay-log-and-the-generic-tests`).
- Architectures: x86-64 and aarch64 both, long-standing (musl project
  documents; **unverified in this session**).
- Static linking is the normal mode; `dlopen` in a static binary does not
  work. SQLite can omit extension loading (`SQLITE_OMIT_LOAD_EXTENSION`);
  the BCR build does not omit it, so the copt needs adding.
- Missing for dcfs, checked in musl master headers (read 2026-12-19):
  `pthread_attr_setsigmask_np` (0 matches in `include/pthread.h`),
  `strerrorname_np` (0 in `include/string.h`). Present: `setfsuid`,
  `setfsgid` (`sys/fsuid.h`), `posix_spawn_file_actions_addchdir_np`
  (`spawn.h`, line 75 of the pinned source), xattr family (`sys/xattr.h`).
- Known differences relevant to dcfs
  (https://wiki.musl-libc.org/functional-differences-from-glibc.html, read
  2026-12-19): C.UTF-8 default locale; no GNU regex API; musl's iconv has no
  `//TRANSLIT`; default thread stack 128k versus glibc's RLIMIT-derived 2-10 MB
  (set with `-Wl,-z,stack-size`). The 128k default matters for any dcfs thread
  that recurses or holds large frames. **Needs a measurement.**
- **`pwrite` on an `O_APPEND` fd** behaves differently on musl 1.2.6-r3
  (`pwrite()` is `pwritev2()` with `RWF_NOAPPEND`), documented in
  `docs/plan/followups/F1356.tsv` and
  `docs/plan/notes/F1335/investigation.md:answer`. dcfs forwards writes to a
  backing file; its append semantics should be checked against this before any
  musl port (**unverified** whether dcfs calls `pwrite` on an `O_APPEND` fd).
- Malloc: mallocng was built for low overhead and hardening, not speed; its
  maintainer says performance-sensitive programs should bring another allocator,
  and multithreaded slowdowns are fundamental to global consistency
  (https://openwall.com/lists/musl/2025/09/05/3 and
  https://openwall.com/lists/musl/2022/09/21/6, via search summary only, read
  2026-12-19). Static musl plus mimalloc fixed a measured gap in wasmtime
  (https://blog.tweag.io/blog/2023-08-10-rust-static-link-with-mimalloc/, search
  summary). Overriding musl's malloc "is harder than with glibc".
- DNS and NSS: not needed by dcfs (grep above). musl has no NSS, which
  would matter only if dcfs ever resolves users or hosts.
- Abseil and libc++ on musl: both build in Alpine's packages; the repo's own
  history (`docs/plan/log.md:2026-10-0405-planning-no-code-changes`, "Alpine's
  libc++/sanitizer runtimes are musl") shows our toolchain's earlier musl use.
  **Unverified here:** Abseil's `absl/debugging` on musl (no `execinfo.h`;
  `__GLIBC__` guards), libc++'s `std::filesystem` and locale on musl.

### 2.3 Others, briefly

- **bionic** (Apache-2.0 / BSD): Android's libc; Linux-host builds are not a
  supported target (**unverified**); no static-glibc replacement path.
- **picolibc** (BSD-3-Clause) and **newlib** (mixed per-file licences,
  **unverified**): embedded libcs with no Linux syscall layer, no pthreads, no
  `fork`; newer libc++ builds accept `RUNTIMES_USE_LIBC=picolibc|newlib`
  (`libcxx/CMakeLists.txt:771,778` in llvm-raw 22.1.8), for baremetal. Not
  viable for a FUSE daemon. Excluded.
- **glibc, dynamic.** See 2.4.

### 2.4 Not replacing glibc at all

LGPL-2.1's operative text (read from `/usr/share/common-licenses/LGPL-2.1`):

- Section 5: a program that "is designed to work with the Library by being
  compiled or linked with it" is a "work that uses the Library", which "in
  isolation, is not a derivative work of the Library, and therefore falls
  outside the scope of this License". A dynamically linked `dcfs` contains
  none of glibc.
- Section 6 applies to a work "containing portions of the Library", that is
  a static link: it may be distributed "under terms of your choice,
  provided that the terms permit modification of the work for the
  customer's own use and reverse engineering for debugging such
  modifications."

PolyForm Noncommercial 1.0.0 (our `LICENSE`) grants changes and new works only
"for any permitted purpose", i.e. noncommercial (`LICENSE`, "Changes and New
Works License"). A commercial customer may not modify. So a statically linked
`main_static` is arguably outside Section 6, and a dynamic `main` is outside the
LGPL's reach. This is a reading of the text, not legal advice; russ's own rule
already treats static LGPL as a violation and dynamic as fine
(`docs/rules/licenses/gpl-no-linking.md:rule-gpl-no-linking`, `AGENTS.md`'s rule
row for F437).

Consequences:

- `//dcfs:main` needs no change. The licences ledger already omits it.
- The ledger rows to close are the static ones. Options per binary:
  - `//dcfs:main_static`: drop it from `SHIPPED_BINARIES`, change the README
    install line to `main`, and keep `main_static` as a test-only (`testonly`)
    artefact, which `gpl_link_test` does not walk
    (`docs/rules/licenses/gpl-no-linking.md:rule-gpl-no-linking`). The initramfs
    copy is already named `guest_main_static` with `testonly = 1`
    (`test/qemu/BUILD.bazel:guest_main_static`). **Unverified:** whether the
    gate accepts `main_static` as testonly while the README installs it; this is
    a repo-shape decision for russ.
  - `//test/qemu:pressure_probe` and the two kernel_bugs helpers: they are
    static because they run in QEMU guests or as host helpers with no loader
    (**unverified per binary**; `ext4_casefold_tune` and
    `btrfs_failed_inode_read` BUILD files set `fully_static_link`). Making
    them `testonly` or dynamic is the same kind of change.
  - Cost: **hours**, no libc port. Risk: a host with glibc older than 2.38
    cannot run `main` built against the 2.41 sysroot (`GLIBC_2.38` in the old
    binary). Fix by pinning the sysroot's libc6 lower, or by documenting the
    floor.
- Why not just this: the README's "easiest to install on another machine"
  (`README.md:building`) is a real property. A statically linked musl dcfs
  would keep it; dynamic glibc loses it.

## 3. Hermetic build fit

The toolchain builds clang, libc++, libc++abi and libunwind from `llvm-raw`
22.1.8 (`MODULE.bazel:llvm-raw`, rows F433, F434 "closed") over a Debian trixie
sysroot (`third_party/llvm/README.md:what-dcfs_llvm-is,pin`). Its libc is the
sysroot's `libc.a`.

- **llvm-libc full build.** `libc` lives in `llvm-raw/libc` and builds with
  `-DLLVM_LIBC_FULL_BUILD=ON` in the runtimes build
  (https://libc.llvm.org/full_host_build.html). The llvm-project Bazel
  overlay includes `libc/` (`utils/bazel/llvm-project-overlay/libc/BUILD.bazel`,
  **unverified: not opened**). Steps: a `libc.a`, `crt1.o` and headers into
  a second sysroot; compiler-rt builtins with `-rtlib=compiler-rt`; libc++
  rebuilt with `LIBCXX_LIBC=llvm-libc` (the PR #99287 name; **unverified**
  merged); Linux UAPI headers already in the sysroot
  (`third_party/llvm/README.md:pin`). Effort: **weeks** to a working
  toolchain config, plus the dcfs port and the wait for missing features;
  only real work shows the number. Pin to 23.1.8 or a main commit, not
  22.1.8.
- **musl.** One archive; two libc config options (`--sysroot` to a musl
  sysroot). libc++ against musl is a supported configuration; the sysroot
  would be built from a pinned tarball with a Bazel rule (a `cc_library`
  glob or `configure_make`; Alpine already shows the build is simple).
  Effort estimate: **days** for the toolchain, **days to a week or two** for
  dcfs (the `_np` calls, the thread stack size, allocator, `pwrite`
  semantics) and the test guests. Estimates, not measurements.
- **Dynamic glibc.** No build change. Effort: hours (above).

aarch64: nothing in the repo's `MODULE.bazel` or README mentions it
(grep, 0 hits), so nothing is built for aarch64 today. All three candidates
support it upstream (llvm-libc, per `platform_support.html`).

## 4. Performance and behaviour risks

- **Malloc.** glibc malloc is per-thread arenas. musl mallocng is a single
  lock under thread contention (see above); llvm-libc's default is not
  Scudo unless enabled. dcfs's daemon is multi-threaded FUSE; mitigation is
  a third-party allocator (mimalloc, MIT; Scudo, Apache-2.0 with LLVM
  exception, already in `llvm-raw/compiler-rt`) linked in explicitly. No
  data for dcfs exists; the benchmark is `bench/` (**unverified** what it
  measures). Measure before committing.
- **pthread.** musl's default stack is 128k; glibc's is ~8 MB. A dcfs
  thread that was tuned under glibc may overflow. llvm-libc's mutex/condvar
  were added in 2026 and libc++ still has a TLS-teardown race open against
  them (issue #194029, above). For dcfs's use of futex-backed
  `absl::Mutex`, the libc only supplies `syscall()`.
- **Per-thread credentials.** dcfs depends on `setfsuid` being a single
  thread's raw syscall (`dcfs/syscalls.cc:fsuid`); on glibc and musl that
  is true, but `setresuid` broadcasts to all threads in both. Do not reuse
  one wrapper for both on a new libc without checking (llvm-libc's
  `setresuid` is experimental, so its semantics are **unverified**).
- **Static PIE startup.** dcfs's `main_static` is non-PIE static today; if
  hardening asks for static PIE, glibc supports it, musl supports it
  (`-static-pie`, **unverified here**), llvm-libc lacks relocation
  processing in its startup (above). Startup cost of static PIE is a
  relocation pass over the binary's `.rela.dyn`; no measurement was made, so
  no number.
- **Locale, `localtime_r`, `strerror`.** `dcfs/syslog_sink.h:localtime_r` reads
  `/etc/localtime` through `localtime_r`. glibc, musl and llvm-libc all
  implement it differently (musl reads TZ from the environment only;
  llvm-libc has `localtime_r` as UTC-only in the C library as far as
  **unverified**). Check the syslog timestamp format.
- **Error text.** Tests that match `strerror` strings (the repo already had a
  "musl-strerror LD_PRELOAD shim",
  `docs/plan/log.md:2026-10-0405-planning-no-code-changes`) will see different
  wording; dcfs's own `strerrorname_np` use is in errno-to-status conversion
  (`dcfs/errno.cc:ErrnoToErrorName`).

## 5. Recommendation, ranked

1. **Do not replace the libc for the shipped daemon. Ship dynamic `main`
   and make the static copies test-only.** It removes the LGPL static link
   (the rows for `main_static`; F438), costs hours, and matches the licence
   reading above. Needs russ's decision on the README's "install the static
   binary" line and the glibc floor (2.38 or lower).
2. **If a static binary must ship: musl plus a pinned allocator.** MIT,
   mature, small. First step: a spike that builds `//dcfs:main_static`
   against a musl sysroot and reports undefined symbols and link errors
   (expected: `pthread_attr_setsigmask_np`, `strerrorname_np`,
   SQLite `dlopen`), then runs the unit tests in one QEMU guest. The spike
   would use the toolchain's clang with `--sysroot=<musl>` and
   `-static`; nothing here was run.
3. **llvm-libc: track, do not adopt.** The licence and toolchain fit are
   perfect and the gap is closing fast (131 missing symbols on 22.1.8, 85
   on 23.1.8, 28 on main). But dcfs still needs `setfsuid`, the `_np`
   calls, `<filesystem>` and `localtime_r` correctness, and its libc++
   support is under test in 2026. Revisit when 24.x ships; first step is a
   re-run of this symbol diff against the new release. If russ wants an
   llvm-libc spike now, it is: build `libc` in full-build mode from
   `llvm-raw` 23.1.8, put it in a sysroot with the existing libc++ built
   with `LIBCXX_LIBC=llvm-libc`, link `//dcfs:main_static`, and list the
   undefined symbols (the same shape as F435, whose result is missing from
   the row).
4. **bionic, picolibc, newlib: no.**

Every claim above that carries "**unverified**" should be checked before it goes
into a decision. Items most worth checking first: (a) whether dcfs calls
`pwrite` on `O_APPEND` descriptors, (b) which rows of
`docs/licenses.md:1-linked-into-the-dcfs-binaries` ("five other") the ledger
omits, (c) whether the pinned Bazel overlay builds `libc` at all, (d) what F435
actually measured.

## Sources and reading dates

All 2026-12-19: https://libc.llvm.org/index.html,
https://libc.llvm.org/full_host_build.html,
https://libc.llvm.org/platform_support.html,
https://libc.llvm.org/headers/index.html,
https://discourse.llvm.org/t/building-libcxx-with-llvms-libc/90657,
https://github.com/llvm/llvm-project/releases, raw.githubusercontent.com
`llvm/llvm-project` `main` and `llvmorg-23.1.8`
(`libc/config/linux/{x86_64,aarch64}/entrypoints.txt`,
`libc/src/dlfcn/dlopen.cpp`, `libc/startup/linux/do_start.cpp`),
https://wiki.musl-libc.org/functional-differences-from-glibc.html,
https://git.musl-libc.org/cgit/musl/plain/ (`VERSION`, `include/*`),
https://openwall.com/lists/musl/2025/09/05/3,
https://blog.tweag.io/blog/2023-08-10-rust-static-link-with-mimalloc/ (the last
two through a search summary, not read directly). Local: llvm-raw 22.1.8 under
the output base's `external/+http_archive+llvm-raw`, the old `//dcfs:main` in
output base `036524c6...`, and the raw lists in
`/tmp/claude-1000/-home-russ-Sources-dircachefs/e1064f16-88ad-474f-b8c1-95ae908c5b68/scratchpad/libc/`
(`undef.txt`, `main_x86_64.txt.base`, `classify.py`).
