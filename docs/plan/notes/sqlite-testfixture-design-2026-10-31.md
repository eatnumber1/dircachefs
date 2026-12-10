# SQLite's own tests through dcfs: design note

Author: foreman-8 (claude-sonnet-5-5), 2026-10-31, for Main's review before any
code. Row F279 (the survey: `F279-sqlite-test-survey-2026-10-29.md`; its facts
are cited here as "F279", not re-derived). russ, 2026-10-31: "I want SQLite's
tests running through dcfs as part of our testing regime."

## Intent, costs, requirements

**Intent.** SQLite is closure software under dcfs twice: it is the cache
database (so dcfs's `sqlite.cc` depends on SQLite's behaviour), and it is the
heaviest real-world client of file system semantics there is (fcntl locks, WAL
shared memory, mmap, fsync, truncate, hot journals, sparse and large offsets).
Its suite is thousands of cases that were written to find exactly the
file-system faults dcfs could have. The test: SQLite's tests behave through dcfs
as they behave on the backing file system.

**Costs russ named** (philosophy: closure not sampling, knowable over
statistical, keep the process small): no hand-picked sample of tests, no
statistical "ran N times and it passed", and no new process machinery. The
suite reuses the xfstests guest pattern (rootfs, native reference, a list of
backing differences) rather than inventing a harness.

**Requirements** (each from the intent, not from the first mechanism):

1. Pinned, hermetic, SHA-verified source, built by Bazel; no host Tcl, no host
   compiler state.
2. The test's SQLite is not dcfs's SQLite (F279, "Answer"): separate repository,
   separate target, nothing in `//dcfs` can depend on it.
3. The test directory is on a dcfs mount over each backing (ext4, xfs, btrfs),
   and the same test files run natively on the backing as the reference.
4. A dcfs failure is a difference from the native run, never an absolute
   pass/fail (SQLite's suite has cases that fail or skip on some kernels).
5. The group set is selected by a rule that can be checked, not by a list
   someone judged. A group that no run can distinguish through dcfs is not in
   the set; a group that was left out says why.
6. The tier comes from measured runtime, and the coverage of dcfs it adds is
   measured and written down.

## The production path, end to end

(`design-note-path`: each slice below names the step it builds.)

1. **Source pin** (slice 1). `MODULE.bazel` gains an `http_archive`
   named `sqlite_src` for `https://sqlite.org/2026/sqlite-src-3530400.zip`,
   with `integrity` sha256
   `d18fa15aec74d8c17e1463f861095adc01b5ad190256acb4f91d22f0368d232b`
   (measured today: 14,557,315 bytes; its SHA3-256 `b834d474...3a8` is the
   survey's, so the two measurements agree). sqlite.org publishes no checksum
   for 3.53.4 (F279: its download page lists only 3.54.1), so the pin is a
   local measurement of a fetch from the canonical host, and the note and the
   `MODULE.bazel` comment say so. A Bazel test checks that `manifest.uuid` of
   the fetched tree equals the hash in the pinned BCR amalgamation's
   `SQLITE_SOURCE_ID` (`sqlite3.h`), so a re-pin of one cannot drift from the
   other. (A manifest-wide SHA3 check, F279's 2,205 `F` lines, is a one-off
   verification, not a recurring test.)
2. **Tcl** (slice 1). `testfixture` is a Tcl application; Tcl 8.5 or later
   (F279, main.mk:1006). No Bazel Central Registry module and no Alpine apk is
   usable: our test binaries are glibc, statically linked, and Alpine's
   `libtcl` is a musl shared library. So Tcl is built from the canonical
   source: `http_archive(name = "tcl")` pinned to tcl8.6.18
   (`tcl8.6.18-src.tar.gz`, sha256
   `14f9af32b1767ff718477a8f974ad03c34341097e6b43f4ce54644ee974e268e`, measured
   from sourceforge's release mirror; tcl-lang.org names 8.6.18 as the latest
   8.6 release and publishes no checksum), with a hand-written overlay BUILD
   (`third_party/tcl/`), static, the way
   `third_party/xfstests/BUILD.xfstests` does it (hand-written `config.h`, no
   autoconf). Tcl is built twice by one
   rule: the library for `testfixture`, and a `tclsh` for the host-side
   generation in step 3.
3. **testfixture** (slice 1). Built from `@sqlite_src` as `main.mk:1770-1801`
   builds it: `TESTSRC` (`src/test*.c`) plus `tclsqlite-ex.c` plus the
   amalgamation `sqlite3.c`, with `TESTFIXTURE_FLAGS` (`main.mk:1779-1792`)
   copied into a `.bzl` list with the line numbers cited, and
   `-DSQLITE_NO_SYNC=1` as main.mk has it. The amalgamation and the generated
   headers (`opcodes.h`, `parse.h`, `sqlite3.h`, the keyword hash) come from
   the tree's own generators (`lemon`, `mkkeywordhash`, `tool/*.tcl`) run
   under the Tcl of step 2 in genrules: that is SQLite's own build, with no
   hand-copied output. The BCR amalgamation is not used here (it would be the
   same SQLite that dcfs uses, and the test's tree needs the matching private
   headers); it is used only for the identity check of step 1. **Open, settled
   by trying in slice 1:** whether Tcl's `unix/` portability layer builds with
   our toolchain flags under `-Werror` (the overlay's `copts` will carry the
   exceptions, each with its reason, as xfstests' does); if it does not, the
   fallback is a precompiled `tclsh` from one more Alpine apk plus a
   musl-linked testfixture (the guest has musl), and this note is revised
   before that slice merges.
4. **Rootfs** (slice 2). A sibling of `//test/qemu:xfstests_rootfs`
   (`mkxfstests_rootfs.py`): `testfixture`, Tcl's `library/` (`init.tcl` etc.,
   which Tcl needs at run time), `test/*.test`, `test/*.tcl`, the test data the
   tests open (`test/*.db`, `test/*.sql`, `test/*.in` as they appear in the
   tree), and busybox; no mount wrapper (`testfixture` never mounts, and the
   guest test mounts and unmounts dcfs itself; the image's busybox `umount`
   ignores `-c`, so the xfstests umount wrapper would not wait for the
   daemon). The scripts live in the rootfs, not in the test directory, so the
   working directory on dcfs holds only what the tests create.
5. **Guest test** (slice 2): C++, not shell
   (`docs/rules/style/cpp-over-shell.md`, which
   `repo_shape:shell_in_the_tree` now enforces over the whole tree, so a new
   `.sh` or a script written as a string is refused): a `qemu_cc_test` over
   `("vdb", fstype, "1G")` for ext4, xfs and btrfs, built on the helpers of
   `test/qemu/guest/guest.h`, with the rootfs of step 4 (the way
   `xfstests_test` boots `//test/qemu:xfstests_rootfs`). It mounts the backing,
   starts dcfs over it, enters a dcfs directory, runs each group's files with
   `testfixture FILE.test`, and judges each file in memory and prints a
   `SQLITE-SUMMARY` line. What was built (2b-ii, `sqlite_guest_test.cc`):
   one boot, no mode flag on the kernel command line. The test mounts the
   rootfs image itself (the device is named by `dcfs_rootfs=`), runs each file
   natively in a directory of the backing disk, then mounts dcfs over a
   directory of the same disk and runs the file again in it; `Judge` compares
   the two. Any glue the guest needs beyond the C++ binary is the thin glue
   `new-guest-script-thin-glue` allows.
6. **Verdict** (slice 2, C++ with its own test, in the guest test's binary):
   see "What counts as a dcfs failure".
7. **Tier and CI** (slice 3): the sizes from the measurements below, the tags
   `sqlite-<fstype>`, a CI job if enormous, the README row.

## Which groups run

The rule, not a list: a test file is in the set if, run natively under
`strace -f -e trace=file,desc` in the guest on a real working directory, it
issues at least one file-system call on a path in that directory (open, fcntl
lock, fsync, ftruncate, unlink, rename, mmap, pread/pwrite, with large offsets
counted when the offset exceeds 2^31) that is not to `:memory:`. That is
knowable: it is one measured run of the native reference, listed in a checked-in
file (`test/qemu/guest/sqlite_groups.txt`, generated by a C++ or Python host
tool, the file names and the syscall classes each reached), and a test fails
if a file of the pinned tree is in neither the list nor the exclusion list (so
a re-pin that adds a test file is a loud failure, not a silent omission).

Starting population: veryquick, which F279 reads as 1,238 files
(`permutations.test:193-200`: allquicktests minus `*malloc*`, `*ioerr*`,
`*fault*`, `*bigfile*`, `*_err*`, `*fts5corrupt*`, `*fts5big*`, `*fts5aj*`,
`*rbucrash*`). Left out of the first set and why, each a stated bound on the
closure:

- the `malloc`/`ioerr`/`fault` families: they inject faults in SQLite's own
  VFS shim (`test_vfs.c`, `test_devsym.c`), above dcfs; they test SQLite's
  handling, not dcfs's behaviour. `oserror.test` (F279: fault-injected unlink on
  the real VFS) is the exception to consider in slice 2 by the rule above.
- `bigfile`: sparse and 2-4 GiB offsets are what the "large offsets" criterion
  covers; they need disk beyond the 1 GiB test disks. Own measurement in
  slice 3 whether the disks can be larger; until then, a stated bound.
- the full set (1,457 files, "takes a long time", F279) is a CI-only
  later widening, decided from the veryquick numbers.

Rename: F279 found one `rename(` in `src/` and so the suite cannot exercise
dcfs's rename through SQLite's journal or WAL. Not a gap this test
claims; dcfs's
rename is covered by pjdfstest and xfstests.

## What counts as a dcfs failure

For each test file F on a backing B, two results: `native(B, F)` and
`dcfs(B, F)`. A result is the testfixture's final counts and, if non-zero, the
list of failed test names (`file-N.M`), read from its stdout (the lines
`N errors out of M tests` and `!Failures on these tests: ...`), plus the
exit status.

A verdict function takes the two results and returns one of:

- **same**: same `M` (tests run) and same failed names. A native failure that
  dcfs repeats is the file system's, not dcfs's; it is listed in
  `sqlite.<fstype>.backing_failures` with the reason (the same lists and the
  same check as `pjdfstest.<fs>.backing_failures`) or, if neither, it is a
  step to triage.
- **dcfs failure**: `dcfs(B, F)` fails a name `native(B, F)` passes, runs fewer
  or more tests than native, exits non-zero where native does not, or times out
  where native does not.
- **no answer** (`fail-no-answer`): native did not complete, either result is
  missing or unparseable, `M` is 0, the summary line is absent, or the
  guest never reached the file. Never a pass.

The verdict's test enumerates those inputs (empty, zero, missing, native
crash, dcfs crash, all-filtered, timeout) and the expected output of each, run
before the function is written (test first). Nondeterminism: a file whose
native result differs between two native runs is not usable as a reference
(`nonreproducible-failure-ratchet`, whose file is not in the tree yet; the
rule I follow is: a row in `problems.md` before any rerun, and the file is
listed with the reason, not retried until it passes). The verdict compares
failed-name sets, never "passes N of N times".

## Tier, runtime, and coverage

- **Tier by measurement.** Slice 2 runs the selected set natively and through
  dcfs on ext4 once, records per-file wall seconds from the guest summary, and
  slice 3 sets `size`, `timeout` and the shard count from those numbers (the
  rule in `test/qemu/README.md`, "Test tiers": "pick the tier from the
  measured duration"). F279's "minutes on a workstation" is not a number I
  use. Expected shape: enormous tier, sharded like xfstests (six shards per
  backing), its own CI tag; if the selected set is small enough, large.
- **Coverage of dcfs.** `bazel coverage` of the new test, per-test lcov diffed
  against the union of the lcovs of the existing tests
  (`tools/coverage_diff.py`, `README.md` "Coverage" in `test/qemu`), written to
  a note naming each dcfs function and branch that only this test reaches, and
  how many. I expect the paths the survey names: fcntl lock ranges, `mmap` of
  a FUSE file, `-shm` I/O, `fsync` and `ftruncate` interleavings, hot-journal
  recovery. That is the expectation, not the claim; the note states the number
  it measures. If it reaches nothing new, the test is reported as such with the
  cost (and the item-2 matrix says whether it is a duplicate).

## Slices (each names its step of the path)

1. **Sources and binary** (path steps 1-3): `MODULE.bazel` pins,
   `third_party/tcl`
   and `third_party/sqlite_src` overlays, the identity test, a host-only
   smoke (`testfixture` runs `select sqlite_version()`-class script and one
   test file in a temp dir; on the host, not as a dcfs test, since it needs no
   root). Heavy, risk in Tcl's build.
2. **Guest, native reference, verdict** (steps 4-6): rootfs, script, native
   run first, verdict function and its tests, the group list and its check,
   measured per-file times for the set. The first version runs only a few
   files to prove the path before the whole set.
3. **Matrix, tier, CI, coverage note** (step 7).

Each slice: Haiku review, then a DeepSeek deciding review, at most two Haiku
rounds; the merge through `merge_lane` after `--config=presubmit` on the tree.

## Not decided here

- The Tcl fallback above, only if the source build does not pass the
  toolchain's warnings.
- Whether `bigfile` needs larger test disks (a measured size, slice 3).
- Whether the full (1,457-file) set joins later.

## What I need from Main

A yes, a change, or a no on: (a) building Tcl from source over using any
prebuilt; (b) the group-selection rule by `strace` classes over a hand list;
(c) the verdict as native-versus-dcfs difference on failed names and counts.
I begin slice 1 (sources and binary, test first) after the reply; slice 1
touches nothing that Main's review changes the shape of except (a).

## Main's rulings (2026-10-31)

- (a) Tcl 8.6.18 from pinned source with an overlay BUILD: yes; static glibc
  like the other test binaries, through Bazel. Neither upstream publishes a
  checksum, so each pin is our own measurement (said in `MODULE.bazel`).
- (b) The group list is checked in, generated by the strace rule, with the
  measurement recorded in this note, and regenerated whenever the SQLite pin
  changes. A test run never depends on a live strace.
- (c) A dcfs failure is a difference from the native run in failed test names
  or counts, plus any dcfs crash, hang or error in its own log. The native
  run's own failures are a known list per backing, not blamed on dcfs.
