<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Licences: what dcfs uses and what that obliges

dcfs's own code is under PolyForm Noncommercial 1.0.0 (`LICENSE`: "Required
Notice: Copyright Russell Harmon", then the licence text; commercial use needs a
separate licence from Russell Harmon). Code copied from elsewhere keeps its own
licence. This file is the inventory of everything else the repository fetches,
builds, links, runs or copies, with the licence as read in the primary source,
how we use it, and what that use triggers if dcfs is shipped as a binary. It is
plan step 4.15, which finishes what step 7.8 started; the gate that keeps our
own files' headers honest is `//tools/repo_shape` (`spdx_licenses`, with
`tools/licenses_allowed.txt` and `tools/third_party_files.txt`).

How it was made: licences are read from the pinned archives in the Bazel
output base (`$(tools/bazel info output_base)/external/<repo>/`), from the
dependency graph (`bazel mod graph`), from the link actions (`bazel aquery
'mnemonic("CppLink", //dcfs:main)'`), from the
`copyright` files inside the pinned `.deb`s, from the kernel tree for the
UAPI headers, and from upstream files at the pinned tag or commit for the
LLVM runtimes and the CI actions. Where a licence could not be read from a
primary source it says **unverified**, with what is missing. The read date is
2026-10-16. SPDX ids are the ones the source states, or the nearest id with
the wording quoted.

## Headline

- **6 components are linked into the shipped dcfs binary** (`//dcfs:main`;
  libfuse, liburing and numactl left in F440: dcfs makes its own FUSE
  mount). By licence: Apache-2.0 (abseil-cpp, gloop: 2), Apache-2.0 WITH
  LLVM-exception (the LLVM runtime libraries: 1), LGPL-2.1 (glibc: 1),
  public domain (SQLite: 1), CC0-1.0 (SipHash: 1).
- **26 more Bazel modules** are in the resolved graph (29 in all): 16
  Apache-2.0, 3 BSD-3-Clause, 1 zlib, 1 GPL-3.0-or-later (gawk, a build
  tool), and 5 **unverified** because they are resolved but never fetched
  (boringssl, jq.bzl, libpfm, stardoc, tcmalloc). 19 are build-only, 2 are
  test or benchmark only, 5 are not fetched.
- **20 other pinned downloads and tools:** 7 build tools (LLVM release,
  the toolchain's runtime `.deb`s, Python, bazel_lib's tool binaries, uv,
  pandoc, Google's style guides) and 13 test or developer tools and images
  (JDK for TLC, act, cthon04, liburing, pjdfstest, pynfs, xfstests,
  xfsprogs, SibylFS's checker, test suite and model source, the two TLA+
  jars, the Debian cloud image).
- **The package sets for the test guests:** 137 Debian trixie `.deb`s (all
  on disk,
  132 with a copyright file: 93 distinct files, 41 GPL, 12 LGPL, 40
  permissive by `Files: *`; the other 5 point at a package that has one;
  none unread).
- **7 CI inputs:** the four `actions/*` (MIT), osv-scanner's action and
  Bazelisk (Apache-2.0), the runner images (unverified).
- **No GPL-only code is linked into dcfs** (only GPL-with-syscall-note
  headers, compile time); `//tools:gpl_link_test` fails the build if an AGPL,
  GPL or LGPL label reaches a shipped binary's link inputs (there is no
  ledger: it went with its last row, F440). One LGPL-2.1 library is
  linked into a shipped binary, glibc (dynamically from the host, and its
  startfiles statically), which is what a shipped binary has to deal with.
- **Three open questions** are at the end; the three the no-linking ruling
  settled are noted there too.

## How dcfs is linked (evidence)

`.bazelrc` sets `build --dynamic_mode=off`, so every library below is linked
as objects into the executable. `bazel aquery` of the two `CppLink` actions
shows, for `//dcfs:main`, the one shipped binary (F1627), and for the
`testonly` `//dcfs:main_static` that the QEMU initramfs uses:

- Object files, not shared libraries: about 150 abseil `.pic.o` and
`sqlite3+/_objs/sqlite3/sqlite3.pic.o` (the `libfuse+`, `liburing+` and
`numactl+` objects the link once took are gone:
`bazel query 'deps(//dcfs:main)'` names no libfuse, liburing or numactl label).
`gloop+` appears only as an include directory. SipHash is one object,
`siphash.pic.o`. - The C++ runtime statically:
`-l:libc++.a -l:libc++abi.a -l:libunwind.a` (the toolchain's builtin libc++) and
`-rtlib=compiler-rt` (the builtins archive). - glibc: `main` is linked
dynamically against the sysroot's glibc (`-lm -lpthread -ldl`, no `-static`), so
at run time it uses the host's glibc (`libc.so.6`, `libm.so.6`, the loader),
which is not in the file. A link still takes three files of the sysroot's
`libc6-dev` statically: the startfiles `Scrt1.o`, `crti.o` and `crtn.o`
(measured 2026-12-19 with `-Wl,--trace` on `//dcfs:main`: no member of
`libc_nonshared.a`, `libc.a`, `libm.a` or any other sysroot archive is taken,
and `crtbegin`/`crtend` are LLVM's `clang_rt.crtbegin.o` and
`clang_rt.crtend.o`, not the sysroot's); `//tools:sysroot_objects_test` shows,
for every shipped binary, that no sysroot object defining a global or weak
symbol beyond those of `tools/sysroot_objects.txt` is linked (`_start`, `_init`,
`_fini`, `data_start`, `__data_start`, `_IO_stdin_used`); it compares symbol
names, so an object with no global symbol (`crtn.o`) rests on the trace, which
repeats with `tools/bazel build //dcfs:main --linkopt=-Wl,--trace` (the link
prints each input file). Their licence is that of `libc6-dev`'s `Files: *`
stanza in its `copyright` file, LGPL-2.1+; Debian's file names none of these
files under an exception. Read at upstream tag `glibc-2.41` (Debian's patches to
these files were not read): `crti.o` and `crtn.o` are built from
`sysdeps/x86_64/crti.S` and `crtn.S`; `Scrt1.o` from `sysdeps/x86_64/start.S`,
`csu/abi-note.c` and `csu/init.c`. `start.S`, `crti.S` and `crtn.S` carry
glibc's special exception in full, `abi-note.c` its first paragraph, and
`csu/init.c` none (it defines `_IO_stdin_used`). The exception's first
sentence: "In addition to the permissions in the GNU Lesser General Public
License, the Free Software Foundation gives you unlimited permission to link
the compiled version of this file with other programs, and to distribute those
programs without any restriction coming from the use of this file." They are
allowed as they are by russ's 2026-12-19 ruling (`gpl-no-linking.md`, same
directory). Russ's 2026-12-22 ruling extends that to any code the compiler
links in for a dynamic-glibc link: "csu/init.c, or any other code linked in
via the compiler doing dynamic linking of glibc, is license-exempt".
`main_static` adds `-static` (the target
has `features = ["fully_static_link"]`) and takes glibc 2.41's `libc.a` and crt
files from the Debian sysroot, so its file contains glibc. It is `testonly` and
not shipped (F1627); the README's install line installs `//dcfs:dcfs`,
which is `main` built with LTO and a profile (`tools/release_build.bzl`).

So `main_static`, which is not distributed, contains LGPL-2.1 code (glibc) in
a static link; a distributed `main` contains no LGPL-2.1 library in a static
link, takes glibc's startfiles from the sysroot, and uses the host's glibc
dynamically.

## Inventory

### 1. Linked into the shipped dcfs binary

| Component | Version | Licence as read | Where stated | Use |
|---|---|---|---|---|
| abseil-cpp | 20260817.0 | Apache-2.0 | `external/abseil-cpp+/LICENSE` (Apache License 2.0); no NOTICE file | static objects |
| gloop (abseil's) | 20260708.rc1 | Apache-2.0 | `external/gloop+/LICENSE`; no NOTICE file | headers only; in `//dcfs:linked_deps` |
| SQLite | 3.53.4 | public domain (SPDX `blessing`) | `sqlite3.h`, `sqlite3.c`: "The author disclaims copyright to this source code. In place of a legal notice, here is a blessing"; the BCR archive has no LICENSE file | one object |
| SipHash (`siphash`) | commit 32d067603b93 | CC0-1.0, elected; MIT and Apache-2.0 WITH LLVM-exception are offered too | `LICENSE_CC0`, and `siphash.c`: "the author(s) have dedicated all copyright and related and neighboring rights to this software to the public domain worldwide"; `third_party/siphash/README.md` | one object, statically linked; in `//dcfs:linked_deps` |
| glibc | 2.41-12+deb13u6 (`libc6-dev` of the Debian 13 sysroot, which only builds dcfs) | LGPL-2.1-or-later; one htl file LGPL-3+; some files under LGPL-2.1+ with a link exception; BSD and others per file | `sysroot/usr/share/doc/libc6-dev/copyright` (DEP-5): "Files: * / Copyright: 1991-2025 Free Software Foundation, Inc. / License: LGPL-2.1+"; "License: LGPL-2.1+-with-link-exception"; "Files: sysdeps/htl/raise.c ... License: LGPL-3+" | dynamically in `main` (the host's glibc), plus the startfiles `Scrt1.o`, `crti.o` and `crtn.o` linked statically into it (`tools/sysroot_objects.txt`); `libc.a` only in `main_static` and the other fully static binaries, which are `testonly` and not shipped (F1627) |
| LLVM libc++, libc++abi, libunwind, compiler-rt builtins | 23.1.8 | Apache-2.0 WITH LLVM-exception; libc++, libc++abi, libunwind and compiler-rt each carry a legacy dual licence (UIUC "BSD-like" or MIT, the user's choice; each one's `LICENSE.TXT` says "dual licensed") | `include/c++/v1/vector`: "Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions ... SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception"; upstream `llvmorg-23.1.8` `compiler-rt/LICENSE.TXT` and `libunwind/LICENSE.TXT`: "The LLVM Project is under the Apache License v2.0 with LLVM Exceptions"; "The libunwind library is dual licensed under both the University of Illinois "BSD-Like" license and the MIT license ... you may choose to use it under either license". The v0.1.0 release bundle carries the five `LICENSE.TXT` texts | static archives in both binaries |
| Linux UAPI headers (`linux-libc-dev` 6.12.107-1 of the sysroot) | 6.12.107 | `GPL-2.0 WITH Linux-syscall-note` | `sysroot/usr/include/linux/fs.h` line 1; its `copyright`: "Files: * ... License: GPL-2" | compile-time headers only; the syscall note exists for programs that include them |

Build configuration only, no code in the binaries: `bazel_tools`, `platforms`,
`rules_cc` (`build_only` in `tools/sbom/pins.json`).

### 2. Bazel modules that are not linked

The resolved graph (`bazel mod graph`) is 29 modules: the three linked above
and these 26. "Fetched" means the directory is in the output base and its
licence file was read there.

| Module | Version | Licence as read | Use |
|---|---|---|---|
| aspect_bazel_lib | 2.19.3 | Apache-2.0 (`LICENSE`) | build rules (via rules_distroless, toolchains_llvm) |
| bazel_features | 1.50.0 | Apache-2.0 | build rules |
| bazel_lib | 3.1.0 | Apache-2.0 | build rules; its toolchains fetch tool binaries (section 3) |
| bazel_skylib | 1.9.2 | Apache-2.0 | build rules |
| gawk | 5.3.2.bcr.3 | GPL-3.0-or-later (`COPYING` is GPL v3) | build tool: `rules_distroless` builds and runs it from source; nothing of it is in an output |
| google_benchmark | 1.9.5 | Apache-2.0 | bench binaries only |
| googletest | 1.18.0.bcr.1 | BSD-3-Clause (`LICENSE`, "Neither the name of Google Inc.") | test binaries only |
| mboworks_bzl | 0.5.1 | Apache-2.0 | build rules (via toolchains_llvm) |
| platforms | 1.1.0 | Apache-2.0 | build configuration |
| protobuf | 35.0 | BSD-3-Clause (`LICENSE`) | dependency of gloop and rules_python; fetched, not linked |
| pugixml | 1.15 | MIT (`LICENSE.md`) | linked into the checks of the TLA+ model (`formal/spec_check`), which are tests |
| re2 | 2025-11-05.bcr.1 | BSD-3-Clause (`LICENSE`) | dependency of gloop; fetched, not linked |
| rules_cc | 0.2.25 | Apache-2.0 | build rules |
| rules_distroless | 0.9.4 | Apache-2.0 | build rules: the `apt` extension and the rootfs |
| rules_java | 9.3.0 | Apache-2.0 | build rules and the JDK toolchain |
| rules_license | 1.0.0 | Apache-2.0 | build rules (dependency of gloop) |
| rules_python | 1.9.0 | Apache-2.0 | build rules and the Python toolchain |
| rules_shell | 0.8.0 | Apache-2.0 | build rules |
| simdjson | 5.3.0 | Apache-2.0 OR MIT at the user's choice (upstream README, "License": `LICENSE` is the Apache-2.0 text, `LICENSE-MIT` beside it; declared Apache-2.0 in `tools/licenses.json`); bundled: a string-view fallback (BSL-1.0), a number-serialization port (MIT or BSL-1.0), runtime-dispatch code from PyTorch (BSD-3-Clause), a Windows dirent header (MIT, tools only) | linked into `graph_diff_tool` (`tools/graph_diff.cc`) and the tests of the tool |
| tar.bzl | 0.6.0 | Apache-2.0 | build rules |
| toolchains_llvm | 1.11.1 | Apache-2.0 | build rules |
| yq.bzl | 0.3.1 | Apache-2.0 | build rules |
| zlib | 1.3.2 | zlib licence (`LICENSE`: "This software is provided 'as-is', without any express or implied warranty") | dependency of gloop; fetched, not linked |
| boringssl | 0.20260413.0 | **unverified** (not fetched) | resolved only (dependency of gloop) |
| jq.bzl | 0.1.0 | **unverified** (not fetched) | resolved only |
| libpfm | 4.11.0.bcr.1 | **unverified** (not fetched) | resolved only (dependency of google_benchmark) |
| stardoc | 0.7.2 | **unverified** (not fetched) | resolved only |
| tcmalloc | 0.0.0-20250927-12f2552 | **unverified** (not fetched) | resolved only (dependency of gloop) |

### 3. Other pinned downloads and tools

| Input | Version | Licence as read | Where stated | Use |
|---|---|---|---|---|
| LLVM release (clang, lld, clang-tidy, llvm-nm, ...) | 23.1.8 (`LLVM-23.1.8-Linux-X64.tar.xz`) | Apache-2.0 WITH LLVM-exception | the headers carry the SPDX line (section 1); no LICENSE.TXT in the tarball | build tool; the runtime parts it supplies are in section 1 |
| Toolchain runtime libraries (the `runtime_debs` of bedrock's toolchain, a set of its own, not the trixie rootfs packages of section 4 although the names coincide: libgcc-s1 and libstdc++6 14.2.0-19 of gcc-14, libgmp10 and zlib1g) | as in `tools/sbom/toolchain_files.txt` | **unverified**: these debs are not read (libgcc-s1 and libstdc++6 have no `copyright` file of their own; GCC's runtime is GPL-3.0-or-later WITH GCC-exception-3.1 upstream, not read here) | | shared libraries the pinned clang needs to run: build tool only, never linked into dcfs |
| libstdc++'s headers (the `plugin_api_debs` of bedrock's toolchain: libstdc++-14-dev 14.2.0-19 of gcc-14) | as in `tools/sbom/toolchain_files.txt` | **unverified**: the deb is not read (GCC's runtime is GPL-3.0-or-later WITH GCC-exception-3.1 upstream, not read here) | | compiles bedrock's clang-tidy plugin (`tools/tidy_plugin`), which only the lint loads: never in a program of ours |
| Python | 3.12 (python-build-standalone, via rules_python) | PSF-2.0 | `lib/python3.12/LICENSE.txt` ("A. HISTORY OF THE SOFTWARE", the PSF licence); the libraries bundled into the standalone build are **unverified** | build tool and the tests' Python (standard library only: every `import` in `*.py` is the standard library) |
| JDK (`remotejdk21_linux`) | Azul Zulu 21.0.9+10 (`release`: `IMPLEMENTOR="Azul Systems, Inc."`) | GPL-2.0 WITH Classpath-exception | `legal/java.base/LICENSE` (GPL v2), `ASSEMBLY_EXCEPTION`, `ADDITIONAL_LICENSE_INFO` | runs TLC only; never distributed |
| bazel_lib tool binaries (uutils coreutils, zstd, bsdtar) | per bazel_lib | uutils coreutils MIT (`coreutils/LICENSE`, "Copyright (c) uutils developers"); zstd and bsdtar **unverified** (the fetched directories hold the binary only) | | build tools |
| uv (via rules_python) | per rules_python | **unverified** (binary only) | | build tool |
| pandoc | 3.12 | GPL-2.0-or-later ("Released under the GPL, version 2 or greater", `pandoc.1`); the archive has no COPYRIGHT file, so the licences of the static binary's Haskell libraries are **unverified** | the man page in the archive | build tool: renders `//man:dcfs.8` from README.md; the output is a man page, not pandoc code |
| Google style guides (`google_styleguide`) | commit b2a398d17f5e (gh-pages tip, 2026-10-17) | CC-BY-3.0 (`LICENSE`: "Creative Commons Legal Code, Attribution 3.0 Unported"; `README.md`: "The style guides in this project are licensed under the CC-By 3.0 License") | `external/+http_archive+google_styleguide/LICENSE` | build input: rendered to Markdown by pandoc for reviewers (`//third_party/google_styleguide:guides`); the rendered copies are derived works credited to Google in `third_party/google_styleguide/README.md`, never shipped |
| Abseil Tips of the Week (`abseil_tips`) | commit e9e24835cb88 (master tip, 2026-10-17) | Apache-2.0 (`LICENSE`: "Apache License Version 2.0, January 2004") | `external/+http_archive+abseil_tips/LICENSE` | build input: indexed by `//third_party/abseil_tips` for reviewers (the posts are read, not copied); the outputs are never shipped |
| act | 0.2.89 | MIT | `external/+http_archive+act/LICENSE` | developer machine only (runs CI in Docker) |
| liburing | 2.14 | MIT or LGPL-2.1 (dual); the sources are `SPDX-License-Identifier: MIT`; one `io_uring.h` is `(GPL-2.0 WITH Linux-syscall-note) OR MIT`; `external/+http_archive+liburing/README`: "All software contained within this repo is dual licensed LGPL and MIT"; `LICENSE` is the MIT text; dcfs elects MIT | `external/+http_archive+liburing/` | test-only: linked into the testonly xfstests programs of the guest only (`third_party/xfstests/README.md`); no dcfs binary links it |
| pjdfstest | 85a8aea9e6 | BSD-2-Clause | `COPYING`: "License for all regression tests available with pjdfstest ... Redistribution and use in source and binary forms, with or without modification, are permitted provided that ... 1. ... 2. ..." (two clauses) | test program run in the guests, built from the fetched source |
| LTP | 20260930 | GPL-2.0 | `COPYING`: "GNU GENERAL PUBLIC LICENSE Version 2, June 1991" | test-only library and lock-case programs run in the guests, built from the fetched source; never distributed or linked into a shipped binary |
| pynfs | pynfs-0.5 | GPL-2.0 (`COPYING`: "This project as a whole is available under the terms of version 2 of the GNU General Public License as published by the Free Software Foundation", no "or later"; the same file names bundled PLY as LGPL-2.1-or-later and the `.x` files a simplified BSD licence, but PLY is not in the tarball: `xdr/xdrgen.py` imports it, and nothing of it is fetched by this pin -- the runner takes it from the distribution's python3-ply package in the guest) | `external/+http_archive+pynfs/COPYING` | test suite run in the guests (the differential runner, `third_party/pynfs/README.md`); never distributed |
| SnapRAID (`snapraid`) | v15.2, commit 47e439ddffa4 | GPL-3.0-or-later (`COPYING`: "The SnapRAID project as a whole ... is provided under the GPL-3.0-or-later License"; its RAID library `raid/` is GPL-2.0-or-later and its TommyDS library `tommyds/` BSD-2-Clause, with `tommyds/tommyhash.c` also MIT (its header cites LICENSES/MIT, which the pin does not ship); `third_party/snapraid/README.md`, "Licence") | `external/+http_archive+snapraid/COPYING` | test-only: built as a statically linked testonly binary and copied into the guest of `//test/qemu:snapraid_smoke_test`; a separate program, never linked into dcfs or a shipped binary |
| Valgrind (`valgrind`: Debian's package; `valgrind.bin`, the callgrind tool and `callgrind.h`) | 3.27.1-0.2 | GPL-3.0-or-later for the programs (`usr/share/doc/valgrind/copyright` of the package: "Files: * ... License: GPL-3.0+"); `callgrind.h` and `valgrind.h` BSD-style, their own ("Notice that the following BSD-style license applies to this one file (callgrind.h) only", Copyright 2003-2017 Josef Weidendorfer) | `external/+http_archive+valgrind/` (the package's own copyright file, `third_party/valgrind/README.md`, "Licence") | test-only: `valgrind.bin` and the tool run as programs in the guest of `//dcfs:instruction_counts_test_uml`; the header's macros are compiled into `testonly` test binaries; never distributed or linked into a shipped binary |
| cthon04 | commit 86a4501a6e1e (mirror linux-nfs/cthon04) | BSD-2-Clause OR GPL-2.0-only (`LICENSE.md` at the pin; russ, 2026-11-28: "cthon04 is allowed", `third_party/cthon04/README.md`, "Licence") | `external/+http_archive+cthon04/LICENSE.md` | test-only: the three lock programs (`tlock`, `tlocklfs`, `tlock64`) are built from the fetched source and run in the guests; never distributed or linked into a shipped binary |
| SibylFS checker (`fs_test_check`, `fs_test_posix`: the prebuilt binaries of release 2015-10-05 of `sibylfs_binaries`) | 2015-10-05 | the code is ISC (`LICENSE.txt` of `sibylfs_src`: "Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby granted, provided that the above copyright notice and this permission notice appear in all copies."); the binaries statically link OCaml's runtime (LGPL-2 with a static-linking exception), Lem's library (BSD-3-Clause; `pmap`, `pset`: LGPL-2), Sexplib (Apache-2.0), ctypes (MIT), `sha`, `unix-fcntl`, `unix-errno` (ISC) and `fd-send-recv` (LGPL-2.1 with the exception). **The distribution of the binaries states no licence**: no licence file in the repository or the archive | `third_party/sibylfs/README.md` has each source; read from the upstream repositories, the libraries by `nm` of the binaries, their versions unknown | test program run in the guests (differential oracle, step 12.18b); fetched by Bazel, never vendored, never in a release artifact. russ ruled (2026-10-17) that test-only use is fine and that caches are not redistribution |
| SibylFS test suite (`sibylfs_test_suite` at 14f8150: 21,070 scripts, a tarball) | 14f81504ca | **no licence stated** anywhere in the repository or the archive (README.md and `test-suite/` only; GitHub's licence API answers 404; no file contains "copyright" or "licen[cs]e"): all rights reserved by default. The scripts come from the generator `tgen` of `sibylfs_src` (ISC) and from hand-written scripts of the same authors, which nothing says | `third_party/sibylfs/README.md` | test input run in the guests, never vendored, never in a release artifact. russ ruled (2026-10-17) that test-only use of the unlicensed suite is fine and that caches are not redistribution |
| SibylFS model source (`sibylfs_src` at 30675bc3b: the Lem files of the model) | 30675bc3b9 | ISC (`LICENSE.txt` at the pin, read 2026-11-09; the same text as the checker's row); `fs_spec/src/posix/` holds copies of POSIX.1-2013 text, The Open Group's, not covered by it | `third_party/sibylfs/README.md`; `docs/plan/notes/ideal-tla-sources-2026-11-09.md` section 1 | a reading reference for `formal/Ideal.tla`, fetched by Bazel, built by nothing, never vendored, never in a release artifact; russ ruled (2026-11-09) that `Ideal.tla` cites it without carrying its notice and quotes no Lem text |
| xfstests (`ltp/fsstress.c`, `ltp/fsx.c`, `src/log-writes`, helpers, the `check` scripts) | v2026.05.17 | GPL-2.0 (`LICENSES/GPL-2.0`; `check` is SPDX `GPL-2.0`, `common/rc` is `GPL-2.0+`, `ltp/fsstress.c` is `GPL-2.0`). **`ltp/fsx.c` states no licence** (header: "Copyright (C) 1991, NeXT Computer, Inc. All Rights Reserverd ... Rewritten 8/98 by Conrad Minshall ... Small changes to work under Linux -- davej."), and 42 C and header files of `src/`, `ltp/` and `lib/` carry no SPDX line (not all are built here) | `external/+http_archive+xfstests/` | test programs and scripts in the guests; never distributed |
| xfsprogs (`libhandle/handle.c` and `jdm.c`, with the headers `include/{handle,jdm,parent,linux,xfs,xfs_fs_compat,platform_defs}.h` and `libxfs/xfs_fs.h`, `libxfs/xfs_types.h`) | 6.13.0 (the Debian `.orig` tarball of `xfsprogs_6.13.0-2`, the guest's own xfsprogs) | LGPL-2.1 (`LICENSES/LGPL-2.1`; "SPDX-License-Identifier: LGPL-2.1" in `handle.c`, `jdm.c` and every header named here, read on 2026-12-19) except `libxfs/xfs_types.h`, SPDX `GPL-2.0` (type definitions and macros only); tools/licenses.json declares the two targets of all the headers by that most restrictive id, `GPL-2.0-only`, since the link walk reads one id per target | `external/+http_archive+xfsprogs/` | libhandle alone, linked statically into the testonly `src/t_immutable` of xfstests; the program runs in a guest and is never distributed. `libxfs/xfs_fs.h` alone is a target of its own, `xfs_fs_header`, which a shipped binary may be compiled against (`docs/rules/licenses/lgpl-header-layouts.md`) |
| TLA+ tools (`tla2tools.jar`) | 1.7.4 | MIT (`License.txt`: "Copyright (c) 2019 Microsoft Research ... The MIT License (MIT)"); `META-INF/LICENSE.txt` is EPL-2.0 (for bundled parts); the jar also bundles `javax.mail`/`com.sun.mail` and `javax.activation` classes whose licences are **unverified** | inside the jar | model checker only |
| Apalache (`apalache.jar`) | 0.63.0 | Apache-2.0 (`LICENSE`: "Apache License Version 2.0, January 2004"); the jar also bundles Z3 (MIT) and Scala and Java libraries whose licences are **unverified** | `external/+http_archive+apalache/LICENSE` | test-only: the proofs of two models of `formal/`; never distributed or linked into a shipped binary |
| crux-llvm (`crux_llvm` of bedrock: the prebuilt `crux-llvm-0.12-ubuntu-24.04-X64`) | 0.12 | BSD-3-Clause (`doc/README.md`: "`crux-llvm` is licensed under the 3-Clause BSD license"; the `LICENSE` file it refers to is not in the archive). The README names Clang, CVC4, Yices (GPL-3.0) and Z3 as bundled with some distributions: none of them is in this one. It holds two bitcode files of LLVM's libc++, and its programs statically link Haskell libraries: the licences of both are **unverified** | `external/bedrock++launched_archive+crux_llvm/crux-llvm-0.12-ubuntu-24.04-X64/doc/README.md` | test-only: run by the proofs of `tools/parser_proof` and `tools/kernel_proof`; never distributed or linked into a shipped binary |
| Linux Kernel Library (`lkl_archive`: `arch/lkl` alone) | commit 81e4bf92d7b9 of github.com/lkl/linux | GPL-2.0-only (`COPYING` of the kernel; SPDX `GPL-2.0` in its files) | `third_party/lkl/README.md` | test-only: compiled with C sources of the kernel.org releases to LLVM bitcode, which crux-llvm reads in the proofs of `tools/kernel_proof`. That bitcode is linked there with the stand-ins of the kernel's calls (`tools/kernel_proof/credential_calls.cc`, ours, `GPL-2.0-only OR PolyForm-Noncommercial-1.0.0`) and with nothing else of dcfs; russ, 2026-12-26: such a proof "can be in a public build cache, just not in the dcfs release itself". Never linked into a shipped binary |
| Z3 (`z3_prebuilt` of bedrock: the prebuilt `z3-4.15.2-x64-glibc-2.39`) | 4.15.2 | MIT (`LICENSE.txt`: "Copyright (c) Microsoft Corporation ... MIT License") | `external/bedrock++launched_archive+z3_prebuilt/z3-4.15.2-x64-glibc-2.39/LICENSE.txt` | test-only: the solver crux-llvm runs; never distributed or linked into a shipped binary |
| TLA+ CommunityModules (`CommunityModules-deps.jar`) | 202610040242 | MIT (`LICENSE`, "Copyright (c) 2019 TLA+"); the `-deps` jar bundles Apache Commons, JGraphT, JUNGrapht, Gson and SLF4J classes whose licences are **unverified** (no per-library licence file in the jar) | inside the jar | trace validation only |
| The kernel's FUSE protocol header (`linux_uapi_fuse_h`: `include/uapi/linux/fuse.h` of Linux v7.3, protocol 7.46) | v7.3 | `(GPL-2.0 WITH Linux-syscall-note) OR BSD-2-Clause`; dcfs elects BSD-2-Clause | line 1 of the file: `SPDX-License-Identifier: ((GPL-2.0 WITH Linux-syscall-note) OR BSD-2-Clause)`; `third_party/linux_uapi/README.md` | compile-time header of `@fusewire//fusewire:fuse_wire` (structs and constants, no functions); declared `BSD-2-Clause` in `tools/licenses.json`. It reaches `//dcfs:main` as a compile-time header since dcfs answers FUSE requests itself (F440) |
| Debian cloud image (nocloud, Debian 13 trixie) | 20261001-2618 | per package inside the image (`/usr/share/doc/*/copyright`): **unverified**, the image is not in this output base | | boots in one systemd test guest; never distributed |

### 4. Test guests: Debian packages

None is linked into dcfs. They run only inside QEMU test guests (or as
host-side helpers run through the glibc loader). The kernel is built from
kernel.org's release (`third_party/linux/`), `GPL-2.0-only`.

Debian (the NFS rootfs, `third_party/debian/debs.lock`: 137 `.deb`s of
trixie, Debian 13, resolved from the snapshots of 2026-10-06 and, for the
`trixie-security` packages, 2026-12-10; the bookworm rootfs this replaced
had 150, see "What changed since bookworm" below). All 137 were fetched by
the build into this output base (the repositories
`+pinned+trixie*_*`: `control.tar.xz` and `data.tar.xz` of
each) and 132 carry a `usr/share/doc/<package>/copyright` file, read from
`data.tar.xz` and grouped here by identical `copyright` file: 93 distinct
files, 41 GPL, 12 LGPL, 40 permissive by the first licence `Files: *`
names. The licences are the `License:` fields of each package's DEP-5 file;
`Files: *` is the licence the package states for the bulk, "others" are
the other licences the file names (a sample, cut at 150 characters where it
ends in "...").

| Packages | `Files: *` | Others in the file |
|---|---|---|
| adduser | GPL-2+ |  |
| attr, libattr1 | GPL-2+ | LGPL-2+ |
| base-files | GPL-2+ | verbatim (the texts under `/usr/share/common-licenses`: AGPL, GFDL, GPL, LGPL) |
| base-passwd | GPL-2 | public-domain |
| bash | GPL-3+ | GPL-3+ with Bison exception; GPL-2+; GFDL-NIV-1.3; Latex2e; BSD-4-clause-UC and MIT-like; BSD-4-clause-UC; MIT-like; permissive |
| btrfs-progs | GPL-2 | GPL-3+ with Autoconf-2.0~Archive exception; FSFAP; GPL-2+; TLP-4; BSD-2-clause; LGPL-2.1+; LGPL-3+ |
| coreutils | GPL-3+ | GPL-3+ and BSD-4-clause-UC; BSD-4-clause-UC; GPL-3+ and ISC; ISC; FSFULLR; GFDL-NIV-1.3 |
| debconf | BSD-2-clause |  |
| debianutils | GPL-2+ | public-domain; SMAIL-GPL |
| diffutils | GPL-3+ | FSFULLR; GPL-3+ and FSFULLR; LGPL-2.1+; GPL-3+ with autoconf exception; GPL-3+ with texinfo exception; LGPL-2.0+; GPL-2+; X11; FSFAP; GFDL-NIV-1.3; ... |
| dmsetup, libdevmapper1.02.1 | GPL-2.0 | LGPL-2.1; BSD-2-Clause; GPL-2.0+ |
| dpkg | GPL-2+ | public-domain-s-s-d |
| e2fsprogs, libcom-err2, libext2fs2t64, libss2, logsave | GPL-2 | GPL-2+; 0BSD; Expat; BSD-3-Clause-Variant; BSD-3-Clause; BSD-4-Clause-CMU; LGPL-2; Apache-2; ISC; GPL or MIT-US-export; Kazlib; Latex2e; ... |
| findutils | GFDL-NIV-1.3+ | GPL-3+; FSFAP; GPL-2+ with Autoconf-data exception; GPL-3+ with Autoconf-data exception; FSFULLR; GPL-2+; X11; public-domain; ... |
| gcc-14-base | free-form file naming: GNU General Public License, GNU Lesser General Public License, BSD, MIT, Artistic, public domain, GPL-3 |  |
| grep | GPL-3+ |  |
| init-system-helpers | BSD-3-clause | GPL-2+ |
| iproute2 | GPL-2 |  |
| keyutils, libkeyutils1 | GPL-2+ | LGPL-2+ |
| libacl1 | GPL-2+ | LGPL-2+ |
| libapparmor1 | GPL-2+ | BSD-3-clause or GPL-2+; LGPL-2.1+; GPL-2; BSD-3-clause |
| libaudit-common, libaudit1 | GPL-2 | LGPL-2.1 |
| libblkid1, liblastlog2-2, libmount1, libsmartcols1, libuuid1, mount, util-linux | GPL-2+ | GPL-2; GPL-3+; LGPL-2.1+; public-domain; BSD-4-clause; Expat; ISC; BSD-3-clause; BSLA; LGPL-2+; LGPL; BSD-2-clause; LGPL-3+ |
| libbpf1 | LGPL-2.1 or BSD-2-Clause | GPL-2.0; GPL-2 with Linux-syscall-note exception; GPL-2 with Linux-syscall-note exception OR BSD-3-Clause; GPL-2+; LGPL-2.1; BSD-2-Clause; ... |
| libbsd0 | BSD-3-clause | BSD-3-clause-Regents; BSD-3-clause-Regents and BSD-2-clause-NetBSD; BSD-3-clause-author; BSD-3-clause-John-Birrell; BSD-5-clause-Peter-Wemm; ... |
| libbz2-1.0 | BSD-variant | GPL-2 |
| libc6 | LGPL-2.1+ | LGPL-2+; LGPL-2.1+-with-link-exception; LGPL-3+; GPL-2+; GPL-2+-with-link-exception; LGPL-2.1+ and GPL-2; GPL-3+; FSFAP; Carnegie; ... |
| libcap-ng0 | LGPL-2.1+ | GPL-2+; GPL-3 |
| libcap2, libcap2-bin | BSD-3-clause or GPL-2 | BSD-3-clause or GPL-2+; BSD-3-clause; GPL-2; GPL-2+ |
| libcrypt1 | free-form file naming: GNU Lesser General Public License, BSD, public domain |  |
| libdb5.3t64 | Sleepycat and BSD-3-clause | Sleepycat; BSD-3-clause; Ms-PL; GPL or Artistic; X11; MIT-old; TCL-like; BSD-3-clause-fjord; GPL-3; zlib; Artistic or BSD-3-clause; GPL |
| libdbus-1-3 | GPL-2+ or AFL-2.1, and Expat and Tcl-BSDish | GPL-2+; BSD-3-clause and BSD-3-clause-generic; LGPL-2.1+; g10-permissive; Expat; Tcl-BSDish; BSD-3-clause; BSD-3-clause-generic; AFL-2.1 |
| libdebconfclient0 | BSD-2-Clause | GPL-2+; BSD-2-clause |
| libedit2 | BSD-3-clause |  |
| libelf1t64 | GPL-3+ | LGPL-3+ or GPL-2+; BSD-2-clause; GFDL-NIV-1.3; LGPL-2.1+; GPL-3+ with Bison exception |
| libevent-core-2.1-7t64 | BSD-3-clause | FSFULLR; FSFULLR-No-Warranty; Expat; BSD-2-clause; BSL; FSFUL; GPL-2+; GPL-3+; ISC; curl |
| libexpat1 | MIT |  |
| libffi8 | Expat | X11; GPL-2+; GPL-3+; MPL-1.1 or GPL-2+ or LGPL-2.1+; public-domain; GPL |
| libglib2.0-0t64 | LGPL-2.1+ | old-glib-tests; AFL-2.0 or LGPL-2.1+; Janik-permissive; LGPL-2+; CC0-1.0; FSFULLR; Iconv-PD; CC0-1.0 or Mingw-PD; ... |
| libgmp10 | GPL-2+ or LGPL-3+ | GPL-3+; GPL-3+ with Bison exception; GPL-2+; LGPL-3+ |
| libgssapi-krb5-2, libk5crypto3, libkrb5-3, libkrb5support0 | free-form file naming: GNU General Public License, BSD, MIT |  |
| libicu76 | MIT | GPL-3 (Debian's own `debian/*` files) |
| libinih1 | BSD-3-Clause |  |
| libldap2 | OpenLDAP-2.8 | FSF-unlimited and GPL-2+ with Autoconf exception; GPL-3+ with Autoconf exception; FSF-unlimited; ... |
| liblzma5 | 0BSD | GPL-2+; LGPL-2.1+; FSFULLR; GPL-3.0-or-later-WITH-Autoconf-exception-macro; none; ... (the GPL parts are xz's tools and build files, not liblzma) |
| liblzo2-2 | GPL-2+ |  |
| libmd0 | BSD-3-clause | BSD-3-clause-Aaron-D-Gifford; BSD-2-clause; BSD-2-clause-NetBSD; ISC; Beerware; public-domain-md4; public-domain-md5; public-domain-sha1 |
| libmnl0 | LGPL-2.1 | GPL-2+ |
| libnfsidmap1, nfs-common, nfs-kernel-server | free-form file naming: GNU General Public License, MIT |  |
| libnl-3-200, libnl-genl-3-200 | free-form file naming: GNU General Public License, GNU Lesser General Public License, MIT |  |
| libpam-modules, libpam-modules-bin, libpam-runtime, libpam0g | BSD-3-clause or GPL | GPL-2; GPL-2+; GPL-3; GPL-3+ with Bison exception; BSD-tcp_wrappers; LGPL-2+; public-domain; Beerware |
| libpcre2-8-0 | BSD-3-clause-Cambridge with BINARY LIBRARY-LIKE PACKAGES exception | BSD-3-clause; X11; BSD-2-clause; public-domain |
| libproc2-0, procps | LGPL-2.1+ | LGPL-2.0+; GPL-2.0+ |
| libpython3-stdlib, python3, python3-minimal | free-form file naming: GNU General Public License, MIT |  |
| libpython3.13-minimal, python3.13, python3.13-minimal | free-form file naming: GNU General Public License, BSD, MIT |  |
| libreadline8t64, readline-common | GPL-3+ | GPL-2+; GFDL-NIV-1.3+; ISC-no-attribution; GPL-3 |
| libreiserfscore0t64 | GPL-2 |  |
| libsasl2-2, libsasl2-modules-db | BSD-3-Clause-Attribution | BSD-3-clause; BSD-2-clause; GPL-3+; GPL-3; BSD-4-clause-UC; RSA-MD; BSD-3-Clause-Attribution and IBM-as-is; ... |
| libseccomp2 | LGPL-2.1 |  |
| libselinux1 | public-domain | GPL-2 |
| libsemanage-common, libsemanage2 | LGPL-2.1+ | GPL-2 |
| libsepol2 | LGPL-2.1+ | Zlib; GPL-2; GPL-2+ |
| libsqlite3-0 | public-domain | GPL-2+ |
| libssl3t64, openssl-provider-legacy | Apache-2.0 | Artistic or GPL-1+; Artistic; GPL-1+ |
| libsystemd-shared, libsystemd0, libudev1, systemd, systemd-sysv | LGPL-2.1+ | CC0-1.0; GPL-2 with Linux-syscall-note exception; Expat; public-domain; GPL-2+ |
| libtext-charwidth-perl | Artistic or GPL-1+ | Artistic; GPL-1+ |
| libtext-wrapi18n-perl | Artistic or GPL-1+ | Artistic; GPL-1+ |
| libtinfo6 | MIT/X11 | X11; BSD-3-clause |
| libtirpc-common, libtirpc3t64 | BSD-3-Clause | GPL-2; __AUTO_PERMISSIVE__; BSD-2-Clause; BSD-4-Clause; LGPL-2.1+; PERMISSIVE |
| libunwind8 | Expat | GPL-2+ |
| liburcu8t64 | CC-BY-4.0 or Expat or GPL-2 or LGPL-2.1 | CC-BY-4.0; Expat; GPL-3+; LGPL-2.1+; CC0-1.0; GPL-2; LGPL-2.1; Expat~Boehm; FSFAP; GPL-2+ with Autoconf-2.0~Archive exception; ... |
| libwrap0 | TCP-wrappers | BSD-3-clause; SSH |
| libxml2 | MIT-1 | ISC |
| libxtables12 | GPL-2 | Artistic; GPL-2+; custom |
| libzstd1 | BSD-3-clause or GPL-2 | zlib; Expat; GPL-2; BSD-3-clause |
| login.defs, passwd | BSD-3-clause | GPL-1; GPL-2+ |
| mawk | GPL-2.0-only | X11; CC-BY-3.0 |
| media-types | ad-hoc |  |
| netbase | GPL-2 |  |
| perl-base | GPL-1+ or Artistic | Expat; REGCOMP, and GPL-1+ or Artistic; GPL-3+-WITH-BISON-EXCEPTION; Unicode; GPL-1+ or Artistic, and Unicode; BZIP; ZLIB; Artistic; ... |
| python3-dbus | Expat | GPL-2+ or AFL-2.1, and Expat; AFL-2.1; GPL-2+ |
| python3-ply | BSD-3-clause |  |
| python3-pyasyncore | PSFL-2 |  |
| python3-standard-xdrlib | Python | expat |
| quota | free-form file naming: GNU General Public License, BSD |  |
| rpcbind | BSD-3-Clause | MIT; PERMISSIVE; GPL-2.0+; BSD-4-clause; BSD-4-Clause |
| sensible-utils | GPL-2+ | All-permissive; configure; installsh |
| strace | LGPL-2.1+ | GPL-2; Expat; GPL-2.0 with Linux-syscall-note exception; LGPL-2.1+ with Linux-syscall-note exception; BSD-2-Clause; BSD-3-Clause; ISC |
| tar | GPL-3+ | GPL-3+ with Bison exception; LGPL-2.1+; LGPL-3+; GPL-2+ |
| tzdata | public-domain |  |
| ucf | GPL-2 |  |
| xfsprogs | GPL-2 | LGPL-2.1; GPL-3+ with autoconf exception |
| zlib1g | Zlib |  |

Not read: 5 packages have no `copyright` file of their own, because their
`usr/share/doc/<package>` is a symlink to another package's directory:
libatomic1, libgcc-s1 and libstdc++6 (to gcc-14-base), libncursesw6 (to
libtinfo6) and libpython3.13-stdlib (to libpython3.13-minimal). Their
licences are those of the package they point at (gcc-14-base is read above:
GPL-3 with the GCC runtime exception, LGPL parts; libtinfo6 is MIT/X11; the
libpython3.13-minimal group is PSF-licensed Python), which is the Debian
packager's statement, not read here from each upstream. There is no
metapackage among the 137, and none is unfetched.

What changed since bookworm (the 150 `.deb`s the bookworm audit counted,
132 on disk, 18 never fetched):

- **No unfetched packages now.** The 18 packages the bookworm audit could
  not read (libexpat1, libgssapi-krb5-2, libicu72, libk5crypto3, libkrb5-3,
  libkrb5support0, liblzma5, libpcre2-8-0, libssl3, perl-base and others) are
  read for trixie where they are in the rootfs: libexpat1 MIT, libicu76 MIT,
  liblzma5 0BSD, libpcre2-8-0 BSD-3-clause-Cambridge, libssl3t64
  Apache-2.0, perl-base GPL-1+ or Artistic, the krb5 libraries a BSD, MIT
  and GPL free-form file. Nothing in the 137 is **unverified**.
- **Removed:** libargon2-1, libcryptsetup12, libelogind0, libfdisk1,
  libgdbm6 and libgdbm-compat4, libgpg-error0, libhogweed6 and libnettle8,
  libidn2-0, libip4tc2, libjson-c5, libkmod2, liblz4-1, libnsl2,
  libnumber-compare-perl, libp11-kit0, libtext-glob-perl, libunistring2,
  sysvinit-utils, usrmerge, util-linux-extra, and the bookworm-only
  libgcrypt20, libgnutls30, libtasn1-6, libperl5.36, perl, perl-modules-5.36
  and libfile-find-rule-perl: none is in the trixie `debs.lock`. With them
  go the LGPL-3+ or GPL-2+ and GPL-3+ libraries nettle, hogweed, idn2,
  unistring and gnutls.
- **Renamed (the 64-bit time_t transition, same upstream, same licence):**
  libdb5.3t64, libelf1t64, libext2fs2t64, libglib2.0-0t64,
  libreadline8t64, libreiserfscore0t64, libssl3t64, libtirpc3t64,
  liburcu8t64; libldap-2.5-0 is libldap2; gcc-12-base is gcc-14-base;
  python3.11 is python3.13.
- **New:** base-passwd (GPL-2), libdebconfclient0 (BSD-2-Clause),
  libevent-core-2.1-7t64 (BSD-3-clause), libglib2.0-0t64 (LGPL-2.1+),
  libicu76 (MIT), libxml2 (MIT-1), liblastlog2-2 (in the util-linux group),
  libpam-runtime (in the pam group), libtext-charwidth-perl and
  libtext-wrapi18n-perl (Artistic or GPL-1+), login.defs (BSD-3-clause, the
  shadow package with passwd), python3-dbus (Expat), python3-pyasyncore
  (PSFL-2), tzdata (public-domain) and **python3-standard-xdrlib**
  (3.13.0-5): its `Files: *` is the `Python` licence (the PSF licence of
  CPython's `xdrlib`, which Python 3.13 removed from the standard library;
  pynfs's generated XDR code imports it) with an `expat` paragraph for the
  Debian packaging. It is permissive and needs no review beyond the PSF
  notice.
- **Licence statement changed:** libc6 (free-form file naming GPL, BSD, MIT
  before; now DEP-5 `LGPL-2.1+`, as the `libc6-dev` of the sysroot in
  section 1 reads), libselinux1 (free-form before; now public-domain with
  GPL-2 parts), libsemanage (free-form GPL before; now LGPL-2.1+),
  libsasl2 (BSD-4-clause before; now BSD-3-Clause-Attribution), strace
  (free-form before; now LGPL-2.1+), libcrypt1 (names LGPL now), base-files
  (free-form before; now GPL-2+), mawk (GPL-2 before; now GPL-2.0-only),
  liburcu (LGPL-2.1+ before; now a choice of CC-BY-4.0, Expat, GPL-2 or
  LGPL-2.1 for the whole), libbsd0 (adds BSD-5-clause-Peter-Wemm).
  None is stricter than before.
- **Nothing new that is GPL-3.0-only, AGPL, non-free or unclear.** Every
  GPL-3 in the table is a `GPL-3` or `GPL-3+` paragraph for one file or for
  Debian's own packaging (libicu76, libdb5.3t64, libcap-ng0, libsasl2,
  libreadline8t64), as in bookworm, or for a program whose licence is
  GPL-3+ and which is not linked into dcfs (bash, coreutils, diffutils,
  grep, tar, findutils, libelf1t64). The words "AGPL" (base-files: the
  shipped common-licenses texts) and "non-free" (libdb5.3t64: a removed
  script; liblzma5: advice) appear in text only, not as a licence of any
  package. The advertising-clause BSD-4-clause entries (bash, coreutils,
  rpcbind, util-linux, libtirpc, libsasl2) are the ones that carry a
  notice duty; all are inherited from bookworm, and libcryptsetup12's
  OpenSSL exception left with that package.

The toolchain's `runtime_debs` (`tools/sbom/toolchain_files.txt`: gcc-14's
libgcc-s1 and libstdc++6 14.2.0-19, libgmp10 and zlib1g) are bedrock's pins;
section 3 describes them and they stay unread. So does its
`plugin_api_debs`, gcc-14's libstdc++-14-dev 14.2.0-19.

Debian trixie sets for the test environments (F1338 S1: `trixie_host`,
`trixie_guest`, `trixie_xfstests`; nothing uses them until S5 and S7). Their
`.deb`s are the closure Bazel fetches for each set, listed in
`third_party/debian/trixie_{host,guest,xfstests}.lock` (172, 64 and 172, 237
distinct, and `trixie_xfstests_build.lock`, 19; 120 are also in the NFS rootfs's
`debs.lock`, so 117 are new to this file, from 81 source packages). All 236
are in the SBOM
(`tools/sbom`). Read on 2026-12-15, not from the output base: from each
source package's `debian/copyright` at the pinned version (81 files, 77 from
`metadata.ftp-master.debian.org/changelogs`; brltty, libxcrypt, linux and
patch from the pinned `.deb` itself, its sha256 checked against the lock,
since the archive keeps no copy of that version). A source's file is the
one its binary packages ship, so no binary of the 117 is read apart.
  The 13 `.deb`s that `trixie_xfstests` gained on 2026-12-19 (acct, dbench,
  duperemove, fsverity and libfsverity0, libpopt0, sysvinit-utils, quota,
  libldap2, libnl-genl-3-200, libsasl2-2, libsasl2-modules-db, libwrap0) add
  six source packages, read the same way from the ftp-master copy of each
  `debian/copyright` (acct 6.6.4-8, dbench 4.0-2.1, duperemove 0.11.2-3,
  fsverity-utils 1.6-1.2, popt 1.19+dfsg-2, sysvinit 3.14-4); the other
  source packages are in the NFS rootfs's audit.

- **No AGPL, no non-free, no unclear licence.** "noncommercially" in
  libunistring's file belongs to a permissive licence text ("commercially or
  noncommercially"), and "non-free" in xz-utils' is advice, as for liblzma5
  above. Every `GPL-3` is a paragraph for one file, a Debian packaging
  file, or a program that is not linked into dcfs.
- **GPL, run as separate programs (test-only, never linked into dcfs):**
  qemu (GPL-2, with LGPL-2.1+ and BSD paragraphs; seabios LGPL-3, ipxe
  GPL-2+, device-tree-compiler GPL-2+ or BSD-2, libslirp BSD-3-clause),
  dwarves (GPL-2.0-only), patchelf (GPL-3.0+), bc (GPL-2.0+), bison, gawk,
  gzip, make-dfsg, patch, sed (GPL-3+), flex (the FLEX licence), m4 (GPL-3+),
  binutils (GPL-3 with the LGPL parts), elfutils (GPL-3+, LGPL-3+ or
  GPL-2+), busybox (GPL-2), numactl (GPL-2; libnuma LGPL-2.1), fio (GPL-2),
  psmisc (GPL-2+), util-linux (GPL-2+), acl (GPL-2+), acct (GPL-2.0-or-later,
  as its source says; the Debian file's header says "GPL-3"), dbench (GPL-2+),
  duperemove (GPL-2, GPL-2+ and BSD-2-Clause paragraphs), sysvinit (GPL-2+,
  with LGPL-2.1+ and GPL-3 files; only `sysvinit-utils`, which acct's init
  script names, is fetched), file (BSD-2-Clause alike), perl (GPL-1+ or
  Artistic).
- **Libraries (LGPL or permissive; used by the programs above):** glibc
  (LGPL-2.1+), libaio, kmod, libexecs, libusb-1.0, alsa-lib, libnbd,
  libnfs, usbredir, vdeplug4, libnl3 (LGPL-2.1), libcacard, libxcrypt
  (LGPL-2.1+ with BSD parts), libtasn1-6 (LGPL-2.1+; GPL-3+ for the tools),
  mpfr4 (LGPL-3+), nettle (LGPL-3+ or GPL-2+), gnutls28 (LGPL-2.1+ and
  LGPL-3+ or GPL-2+), libidn2 (LGPL-3+ or GPL-2+), libunistring (GPL-3+
  or LGPL-3+ choices in the file), libgc (permissive), guile-3.0 (LGPL-3+
  with GPL-3 parts), gdbm (GPL-3+), libsigsegv (GPL-2+), glusterfs
  (LGPL-3+ or GPL-2), ceph (LGPL-2.1 with Apache-2.0, APSL-2.0, BSL-1.0,
  CC-BY-SA-3.0 and BSD paragraphs), rdma-core (BSD-MIT or GPL-2), boost1.83
  (BSL-1.0), fmtlib (MIT-like with an embedded exception), capstone,
  pcsc-lite, p11-kit, pmdk (BSD-3-clause; one CDDL paragraph), libjpeg-turbo
  (IJG, BSD-3-clause, zlib), libpng1.6, pixman (MIT), jansson and json-c
  (MIT), liburing (MIT; LGPL-2.1+ or MIT), fsverity-utils (MIT; `fsverity` and
  libfsverity0), popt (Expat; libpopt0, which dbench links), libzstd and zlib
  as above.
  libnfs and cryptsetup (GPL-2+ with an OpenSSL exception) carry GPL
  paragraphs for tools; the libraries are LGPL.
- **MPL-2.0:** nss and nspr (the Mozilla crypto and runtime libraries QEMU's
  dependencies pull in): used unmodified as shared libraries, so the file-level
  copyleft is not triggered.
- **Build-only packages (trixie_host).** The kernel build tools are
  pinned inputs and in the SBOM like the rest: bc, binutils (with
  binutils-common and binutils-x86-64-linux-gnu), bison, flex, m4,
  make-dfsg (`make` resolves to make-guile) with guile-3.0 and libgc,
  patch, perl, libelf-dev, libzstd-dev, zlib1g-dev, libcrypt-dev,
  linux-libc-dev. They run during a kernel build and put no code into dcfs
  or the guests' trees; the SBOM has no build-only mark for a `.deb`, so
  they are test-only entries like the other trixie packages. The
  kernel they build is GPL-2.0-only with the syscall note and is not
  redistributed.
- **`trixie_xfstests_build` (2026-12-19: the libraries that link two xfstests
  programs):** libacl1-dev, libattr1-dev, libgdbm-dev, libgdbm-compat-dev and
  uuid-dev, with the 19 `.deb`s of their closure
  (`third_party/debian/trixie_xfstests_build.lock`; the five -dev packages are
  the only ones in no other lock; the rest are the C library's headers and the
  shared libraries the -dev packages name). Their source packages (acl GPL-2+
  with LGPL-2.1+ libraries, attr GPL-2+ with LGPL-2+ libraries, gdbm GPL-3+,
  util-linux, glibc, libxcrypt, linux, rpcsvc-proto: BSD-3-clause with
  permissive and GPL-3+-with-autoconf-exception build files) are in the audit
  above or, for rpcsvc-proto, read from its ftp-master `debian/copyright` on
  2026-12-19. Only the static libraries libacl.a, libattr.a, libgdbm.a and
  libgdbm_compat.a and the headers (uuid.h among them) are used: they are
  linked into two test-only programs that run in a guest and are never
  shipped, and into no image. Linking LGPL and GPL-3+ code statically into a
  program that is distributed would oblige its recipient; these programs are
  not.
- **`trixie_python` (F1541: the kernel build's python3):** its 25 `.deb`s
  (`third_party/debian/trixie_python.lock`) are all in the NFS rootfs's
  `debs.lock` at the same versions, so every source package of it (python3.13,
  PSF-2.0 with the GPL-free packaging noted above, expat, openssl, sqlite3,
  readline, ncurses, libffi, db5.3, bzip2, xz-utils, zstd, zlib, util-linux,
  gcc-14, glibc, tzdata, netbase, media-types, debconf) was read in that
  audit; nothing is new to read and no `debian_sources.tsv` row is added. It
  runs only during a QEMU kernel build and puts no code into dcfs or the
  guests.
- **Not audited per binary package**: the summary groups by source package,
  so a binary of a source with several licences (util-linux, glibc, qemu,
  perl) is as wide as the source. A binary-by-binary reading would
  need the `.deb`s themselves; it is left until a set is shipped (S7).

### 5. CI

| Input | Pin | Licence as read | Use |
|---|---|---|---|
| actions/checkout | `3d3c42e5aac5` (v7.0.1) | MIT ("The MIT License (MIT) Copyright (c) 2018 GitHub, Inc. and contributors", `LICENSE` at that commit) | workflows |
| actions/cache | `55cc83458639` (v6.1.0) | MIT (same text) | workflows |
| actions/upload-artifact | `ea165f8d65b6` (v4.6.2) | MIT (same text) | workflows |
| actions/download-artifact | `d3f86a106a0b` (v4.3.0) | MIT (same text) | workflows |
| google/osv-scanner-action | `a345acffa64b` (v2.6.0) | Apache-2.0 (`LICENSE` at that commit); the osv-scanner it runs is **unverified** here | `osv` job |
| Bazelisk | v1.29.0 (`tools/bazel`, `BAZELISK_VERSION`) | Apache-2.0 (`LICENSE` of `bazelbuild/bazelisk`, master) | downloaded by `prepare.sh` on runners and by the same script elsewhere; not in the repository |
| the ubuntu-24.04 hosted runner; the `act` runner image `ghcr.io/catthehacker/ubuntu@sha256:62d572...` | not ours | **unverified** (GitHub's and catthehacker's images) | where the jobs run |

## What is redistributed

- **The repository** is private (russ, 2026-11-18: "The repo
  was once public, a much earlier version. I'm not concerned. If someone has
  that code, they have a license to it and that's ok. The repo has been private
  for a while."). It holds our files, the patches in `third_party/*/`, build
  overlays and lock files; no third-party source. Its history holds removed
  patches to GPL and LGPL code
  (`third_party/libfuse/0001-attr-generation.patch`,
  `third_party/qemu/0001-add-dcfs-device-config.patch`, the ubdsrv patches of
  2023), none in the tree.
- **CI artifacts** (`upload-artifact`): Bazel profiles, test logs and
  `outputs.zip` (guest consoles), the lcov report, the badge JSON. They hold
  our coverage and log text, not third-party binaries.
- **CI caches** (`actions/cache`): the Bazel repository cache (the downloaded
  archives: the LLVM tarball, LTP, xfstests and pjdfstest
  source, the Debian `.deb`s), the disk cache (compiled objects, including
  those of abseil and the glibc pieces) and the extracted LLVM
  toolchain.
  Settled (russ, 2026-10-17: "No, it's fine since we're not shipping it"):
  these caches are not redistribution, because nothing from them ships.
- **dcfs v0.1.0 is published as a binary.** Its bundle was put together by
  hand: the binary, `THIRD_PARTY_NOTICES.md`, `licenses/`, the SBOM files and
  `SHA256SUMS`; the obligations below apply to it. Its `SHA256SUMS` listed
  `RELEASE_NOTES.md`, which is not published, and the files inside the
  licences archive, so `sha256sum -c` failed on a good download. From the next
  release one target makes everything published, `//tools/release:bundle`
  (below).

## Obligations if a dcfs binary is shipped

What each linked component asks for in a distributed `main` (the one shipped
binary, F1627). This is a reading of the licence texts, not legal advice.

| Component | Obligation |
|---|---|
| abseil-cpp, gloop (Apache-2.0) | Give recipients a copy of the licence; keep copyright and attribution notices; carry any NOTICE file (there is none in either archive); state changes (we change none of their sources). |
| LLVM runtimes (Apache-2.0 WITH LLVM-exception) | The exception lets the embedded portions be redistributed in object form without Apache sections 4(a), 4(b) and 4(d) (the licence copy, the change notice, the NOTICE carry); nothing is owed for a binary. Redistributing the source would need the licence text; the v0.1.0 bundle carries it, and a pinned copy must come from the upstream tag. |
| SQLite (public domain) | None. |
| SipHash (CC0-1.0) | None. |
| glibc (LGPL-2.1+) | `main` links the installing host's glibc dynamically (F1627), and the host's package carries the obligations for it; dcfs needs glibc 2.38 or later on the host (`kGlibcFloor` in `tools/shipped_glibc_test.cc`). The startfiles `Scrt1.o`, `crti.o` and `crtn.o` are glibc code inside the file, LGPL-2.1+. Russ's 2026-12-22 ruling exempts them (section 1, the glibc row), so no LGPL-2.1 section 6 duty is recorded for them; the v0.1.0 bundle still carries the licence text and the object files. The static glibc of the `testonly` builds is never distributed. |
| Linux UAPI headers | None for the binary: the Linux-syscall-note exempts programs that use the headers. |
| Everything in sections 2-5 | Not in the binary. Source or notice duties arise only if the tool, image or archive itself is redistributed (the cache question). |

**Shipping a binary** (russ, 2026-10-17): a release binary is ideally a goal,
and may require the system's glibc to be installed (a dynamically
linked `main`); the static target stays for people who build by hand. The
build change is step 7.9, parked late. The relink recipe stays unmeasured
until then.

**The release bundle** (`//tools/release:bundle`, built optimized whatever the
command line says) is a directory of exactly the published files: `dcfs` (the
toolchain's `llvm-strip` of `//dcfs:dcfs`), its manual page
`dcfs.8`, `THIRD_PARTY_NOTICES.md`, `dcfs-<version>.shipped.cdx.json`,
`dcfs-<version>.shipped-debs.cdx.json`, `linked_deps.txt` and `SHA256SUMS` over
those and nothing else, so that `sha256sum -c SHA256SUMS` passes in a directory
that holds only them. The version is `kVersion` (`dcfs/version.h`), which the
module version of `MODULE.bazel` must agree with (a `-dev` suffix aside:
`//tools/release:bundle_test`). The notices are generated
(`tools/release/notices.h`) from `tools/release/components.txt`, the SBOMs the
build makes from the pins (the versions), `tools/licenses.json` (the licence of
what the link graph holds) and the licence files of the pinned archives, which
end the file verbatim, one section each, in code fences longer than any run of
backticks in the text. `//tools/release:notices_test` ties the components to
`//dcfs:linked_deps` and the shipped SBOM both ways (a linked repository that
carries code, or an SBOM component, with no row fails, and so does a row for
what is not linked), and `//tools/release:bundle_test` checks the files, the
sums, that the binary is stripped, needs glibc `kGlibcFloor` at most and prints
its version. Where the texts come from: abseil-cpp's and gloop's `LICENSE` and
the five LLVM `LICENSE.TXT`s from the pinned archives (LLVM's from the source
archive `llvm-project-23.1.8.src` of the same tag, so no `http_file` was
needed), Debian's `libc6-dev` copyright file from the sysroot's package,
`fuse.h` (the header carries its BSD text) from its pin, dcfs's own `LICENSE`
from the tree; glibc's `COPYING.LIB` is the one text fetched for the purpose
(`http_file` `glibc_copying_lib`, the upstream tag of the sysroot's glibc: the
Debian package names `/usr/share/common-licenses/LGPL-2.1` and carries no
copy); SQLite has no text to carry. The three glibc start-up objects v0.1.0
shipped as files are not in the bundle (question 4 below).

<!-- rules: gpl-no-linking -->

## Our own tree

<!-- rules: spdx-licenses -->

Outside the gate, by design, so that no header is required or checked
there, though some carry one: Markdown, `*.txt` lists,
`*.cfg` model configurations, `*.query` matchers, fixture and testdata
directories (sample inputs), `.claude/agents/` and `CLAUDE.md`, and
`third_party/e2fsprogs/mke2fs.conf` (below).

### Third-party-derived content in the tree

| File | Derived from | Licence of the source | Marking |
|---|---|---|---|
| `tools/base/fhtest.c`, `test/qemu/guest/init`, `test/qemu/scripts/mkinitramfs.sh`, `test/qemu/scripts/run-qemu.sh` | russ's own `fuse-generation-qemu` repository (one commit, by Russell Harmon, no licence file) | his own copyright | headed `PolyForm-Noncommercial-1.0.0`, with "Copied from" / "Adapted from"; `tools/base/fhtest.c` is a hash-checked unmodified copy and keeps its own comment, no header |
| `tools/base/testutil.c` (`BTRFS_IOC_SUBVOL_CREATE` and `struct btrfs_ioctl_vol_args` and `FS_IOC_SHUTDOWN`), `tools/kernel_bugs/ext4_casefold_tune/casefold_helper.c` | the kernel's UAPI headers `<linux/btrfs.h>`, `<linux/fs.h>`, `<linux/ext4.h>` | `GPL-2.0 WITH Linux-syscall-note` (line 1 of each header in the kernel tree) | headed `PolyForm-Noncommercial-1.0.0`; the comments name the licence and the note |
| `bedrock/syscalls.h`: `struct linux_dirent64` | the kernel's `include/linux/dirent.h`: `SPDX-License-Identifier: GPL-2.0`, no syscall note, not a UAPI header (the sysroot defines no such struct) | GPL-2.0 for the header; the five-field layout is the getdents64 ABI | headed `PolyForm-Noncommercial-1.0.0`; the comments are our own words and name the kernel header |
| `third_party/tlaplus/overrides/tlc2/overrides/TLCOverrides.java` | CommunityModules' class of the same name | MIT | headed `MIT`, listed with provenance |
| `third_party/tlaplus/patches/tlc2/util/StatePoolWriter.java` | the class of the same name of TLC 1.7.4 | MIT | headed `MIT`, listed with provenance |
| `third_party/e2fsprogs/mke2fs.conf` | e2fsprogs 1.47.4's `misc/mke2fs.conf.in`, apart from a header comment of ours and one change | `GPL-2` for `Files: *` in Debian's e2fsprogs `copyright`; no header of its own | unheaded data file; listed test-only `GPL-2.0-only` in `tools/third_party_files.txt` and in `third_party/e2fsprogs/README.md` (settled below) |
| `third_party/xfstests/shim/xfs/*.h` | written here as stand-ins for xfsprogs' `<xfs/xfs.h>` and `<xfs/xqm.h>`; the first includes xfsprogs' own `<xfs/xfs_fs.h>` | n/a | headed `PolyForm-Noncommercial-1.0.0` |
| `tools/base/testutil.c` names corpus | written independently "in the spirit of" xfstests generic/453 and generic/454 (GPL-2.0, Oracle) without copying code | n/a | stated in its comment |

### Patches in `third_party/`

| Patch | Modifies | Licence of what it modifies | Marking |
|---|---|---|---|
| `xfstests/0001-dcfs-guest.patch` | `check` (`GPL-2.0`) and `common/rc` (`GPL-2.0+`) | GPL-2.0-only for the combination | `tools/third_party_files.txt`: `GPL-2.0-only`, test-only |
| `pjdfstest/0001-linux-portability.patch` | `tests/conf`, `tests/misc.sh` | BSD-2-Clause (`COPYING`) | `tools/third_party_files.txt`: `BSD-2-Clause`, test-only |
| `liburing/0001-absolute-cc-for-configure.patch` | the BCR overlay `BUILD.bazel` of liburing (its line 1 is `SPDX-License-Identifier: Apache-2.0`) | Apache-2.0 | `tools/third_party_files.txt`: `Apache-2.0`, role build; the added lines are ours (PolyForm-Noncommercial-1.0.0), the context lines the overlay's |

The patch files themselves carry no SPDX line (a patch is a diff that
`patch` applies, and the gate does not read `.patch`); their marking is the
row above and this table.

There are no kernel patches in the tree. `third_party/linux/` holds
`required_options.txt`, the kernel build rules and a README: the test kernels
are kernel.org's releases, unpatched. The kernel patches russ sends upstream
(`docs/plan/notes/kernel-patches.md`) and their test suite
(`~/Sources/fuse-generation-qemu`) live in other trees; a patch to the kernel
is GPL-2.0 and would be marked so if it ever landed here.

### SibylFS

Its checker, test suite and model source are in section 3; the pins are
`third_party/sibylfs/README.md`. Nothing from SibylFS is in the tree: the
model source is a reading reference that `formal/Ideal.tla` (step 12.16a)
cites by line and quotes no text of (russ, 2026-11-09: cite, no notice).
`formal/dcfs.tla` and `design.md` cite its vocabulary (call, effect,
return), which is an idea, not text.

## Open questions

Pending russ's decision.

1. **LLVM's licence text** is now taken from the pinned source archive of the
   same tag (`llvm-raw`), so it is pinned; the open part is whether a binary
   alone needs it (the exception says no, above) and whether the five texts,
   which are one text with the legacy licences added, are what russ wants
   carried.
2. **Unverified licences** (listed above): five unfetched Bazel modules, the
   toolchain's runtime `.deb`s, the Debian cloud
   image, the bundled libraries of the TLA+ jars and of the standalone Python,
   zstd, bsdtar and uv binaries, pandoc's Haskell libraries. All are build or
   test inputs. Reading them needs archives the build does not fetch; a later
   pass can close them.
3. **The gate misses the `BUILD.<name>` overlays** and `.patch` files; making
   it read both is a small change to `//tools/repo_shape`, not made yet.

Questions the release bundle raises (no legal judgement made):

4. **The glibc start-up objects.** v0.1.0 carried `Scrt1.o`, `crti.o` and
   `crtn.o` as files; the bundle has neither them nor their source, and keeps
   glibc's licence text. Settled (russ, 2026-12-23): "For glibc's start-up
   files, we don't modify them, so don't need to ship their source, and
   shipping the glibc license is sufficient."
5. **`fuse.h`.** The notices carry the whole header (33 KB), which holds the
   BSD-2-Clause text the GPL-or-BSD choice elects; v0.1.0 did the same. Only
   its licence comment would be shorter, but not a verbatim file.
6. **dcfs's own licence in the notices.** PolyForm Noncommercial is the first
   licence text of the notices; whether its terms (not an OSI licence) need a
   stated copyright holder line there is russ's.
7. **The notices name the build, not the commit.** v0.1.0's said "Built from
   commit ..."; a stamp would make the bytes depend on the checkout, so the
   generated file carries the version only.

Settled by the no-linking ruling (russ, 2026-11-01: "GPL code is fine as
long as we don't link against it ... If you use GPL software, add a test that
fails if our code links against it"): the three below are test-only and never
linked into a shipped binary, and
`//tools:gpl_link_test` fails if any of them ever becomes a link input.

- **`ltp/fsx.c`** has no licence grant. It is built from the fetched archive
  for tests and never distributed, but a file with only a 1991 NeXT
  copyright line is not covered by xfstests's GPL-2.0 tree. Kept.
- **`third_party/e2fsprogs/mke2fs.conf`** is e2fsprogs's file apart from a
  header comment of ours and one change; it is test-only data. Kept with its
  `GPL-2.0-only` marking.
