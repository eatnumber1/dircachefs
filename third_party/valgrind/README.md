# Valgrind 3.27.1 (pinned): the instruction counter of the operations' pins

Valgrind's callgrind counts the instructions a program runs, which, for one
binary with a fixed environment, is the same number every time. Row F1640's
`//dcfs:instruction_counts_test_uml` runs the dcfs test binary under it in a UML
guest and holds each operation's count to `dcfs/instruction_counts.txt`. It is
test-only: Debian's package, unpacked here, copied into the guest as a program
and run there; never linked into dcfs or shipped. (`callgrind.h`, the client
requests that mark each operation's counters, is compiled into the test
binary: see "Licence".)

## Pin

Debian's `valgrind_3.27.1-0.2_amd64.deb`, from the snapshot of the day it first
appeared in the archive (`snapshot.debian.org/mr/file/<sha1>/info`:
`first_seen` 20260722T203807Z), so the URL names the same bytes for good.
Declared in `MODULE.bazel` (`http_archive` `valgrind`, `type = "deb"`):

- **sha256** `cf3a594ffd254a43934089bba36bdfc51026e0d7016a9bf1015d97cf91ce44c7`
  (`sha256sum` of the downloaded file, 2026-12-22).
- Trixie's 3.24.0 does not do: it lacks syscall 428 (`open_tree`), which
  `CloneSource` makes, so the daemon's own code could not run under it; 3.27.1
  runs it unchanged, with no harness branch.

## What is used

`BUILD.valgrind` (the overlay) unpacks the package's `data.tar.xz` and keeps
`usr/bin/valgrind.bin`, `callgrind-amd64-linux`, `vgpreload_core-amd64-linux.so`
and `default.supp` of `usr/libexec/valgrind`, the files the guest needs with
`VALGRIND_LIB` set to their directory (they are statically linked: the guest
needs no libc for them), and `callgrind.h` and `valgrind.h` of
`usr/include/valgrind`.

## Why the counts do not depend on the executor

glibc picks `memcpy`, `strlen` and the like by the CPU's features at run time.
Under valgrind the program does not see the host's CPU: valgrind answers
`cpuid` itself, with a synthetic CPU (a fixed Intel Core i7 brand string, family
and feature bits) limited to what it emulates, which is the same on every host
that has AVX2, and glibc's choice follows from that. Measured on 2026-12-22:
the child printed `Intel(R) Core(TM) i7-4910MQ CPU @ 2.90GHz`, leaf 1
`306c3,2100800,7ffafbff,bfebfbff` and leaf 7 `427aa,0,0` in each of 12 guests
that ran on AMD EPYC 9575F, 9754 and 9755 hosts (and, on the day before,
counts equal on an EPYC 4585PX and a Xeon 8481C). A host with no AVX2 would
differ, and no executor is such.

## Licence

Valgrind is GPL-3.0-or-later (`usr/share/doc/valgrind/copyright` of the
package: "Files: * ... License: GPL-3.0+"); the programs run as separate
processes in a guest and nothing links them. `callgrind.h` and `valgrind.h` are
BSD-style, their own ("Notice that the following BSD-style license applies to
this one file (callgrind.h) only", Copyright 2003-2017 Josef Weidendorfer); the
test binary is `testonly` and never distributed. `tools/licenses.json` declares
the repository by its most restrictive id.
