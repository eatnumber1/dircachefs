# The first SQLite files of the guest test, by measurement

F360.2b-ii, 2026-11-18, Claude Sonnet 5.5. The spec ("2b-ii" of
`docs/plan/notes/sqlite-guest-test-spec-2026-11-07.md`) asks for `select1.test` plus
one lock file and one journal file, "chosen by measuring that each reaches the
file system". This note is that measurement and the choice that follows from
it.

## Measurement

Run on 2026-11-18, by Claude Sonnet 5.5, in the unit-test guest, from a
scratch `qemu_cc_test` (not committed) that mounts `//test/qemu:sqlite_rootfs`
the way `sqlite_guest_test.cc` does. For each candidate it ran, with the
working directory `/tmp/test_tmpdir/s-FILE`, a directory of the ext4 `vdb`
disk (`TEST_TMPDIR`):

```sh
/usr/bin/strace -f -c -o OUT -e trace=fcntl,openat,open,unlink,pwrite64,pread64,fsync,fdatasync,ftruncate,mmap,rename /sqlite_root/sqlite/testfixture /sqlite_root/sqlite/test/FILE.test
```

and printed OUT, the `strace -c` summary, after `=== FILE` and `exit=N` lines.
The Bazel command was

```sh
python3 -I tools/agents/bazel_gate.py bazel test --test_output=all --ui_event_filters=+info //test/qemu:strace_scratch_test
```

and its whole output is `captures/strace.txt` (the header of that file
records the command, the directory, the exit status and the date), with one
change: every carriage return is removed, because the guest console ends its
lines with CR CR LF and git counts a lone CR as binary (the repository's
no-binary-blobs check refused the file with them). The run was not served from
the cache.

Why the first attempt found no strace (exit 127): the unit-test initramfs
that `qemu_cc_test` builds does not carry it. `@alpine_strace//:root` is in the
list of the `initramfs` genrules of `test/qemu/BUILD.bazel` (the e2e guests),
and `mkinitramfs.sh --unit` installs the Alpine files only for the `dmsetup`
option (`@alpine_dmsetup//:root`). The scratch run added `@alpine_strace//:root`
beside it, which puts `/usr/bin/strace` and musl at their Alpine paths; strace
then ran.

No summary lists `fsync`, `fdatasync` or `open` for any file, and only
`pager1` lists `rename` (2 calls), so the table has no column for them. `mmap`
is in every summary (2 calls, 11 for `pager1`) and is not tabulated. A blank in
the table is a call the summary did not list.

The three files chosen below, as the capture has them:

```capture=docs/plan/notes/sqlite-guest-files-2026-11-18/captures/strace.txt
=== select1
exit=0
% time     seconds  usecs/call     calls    errors syscall
------ ----------- ----------- --------- --------- ----------------
 27.57    0.003138           3       826           pwrite64
 25.33    0.002883           2      1342           fcntl
 20.02    0.002279          14       160           openat
 18.60    0.002117          27        77           unlink
  8.36    0.000952           2       322           pread64
  0.12    0.000014           7         2           mmap
------ ----------- ----------- --------- --------- ----------------
100.00    0.011383           4      2729           total
```

```capture=docs/plan/notes/sqlite-guest-files-2026-11-18/captures/strace.txt
=== lock
exit=0
% time     seconds  usecs/call     calls    errors syscall
------ ----------- ----------- --------- --------- ----------------
 27.26    0.000968           3       318           fcntl
 20.53    0.000729           4       149           pwrite64
 19.32    0.000686          18        38           openat
 18.92    0.000672           4       152           pread64
 13.49    0.000479          31        15           unlink
  0.48    0.000017           8         2           mmap
------ ----------- ----------- --------- --------- ----------------
100.00    0.003551           5       674           total
```

```capture=docs/plan/notes/sqlite-guest-files-2026-11-18/captures/strace.txt
=== journal2
exit=0
% time     seconds  usecs/call     calls    errors syscall
------ ----------- ----------- --------- --------- ----------------
 46.48    0.002772           3       894           pwrite64
 37.58    0.002241           1      1185           pread64
  7.61    0.000454           1       237           fcntl
  5.28    0.000315          22        14           ftruncate
  1.93    0.000115           3        30           openat
  1.12    0.000067          11         6         1 unlink
  0.00    0.000000           0         2           mmap
------ ----------- ----------- --------- --------- ----------------
100.00    0.005964           2      2368         1 total
```

`pager1.test` exits 1 natively, with two failed tests:

```capture=docs/plan/notes/sqlite-guest-files-2026-11-18/captures/strace.txt
2 errors out of 1373 tests on (none) Linux 64-bit
!Failures on these tests: pager1.4.7.2 pager1.4.8.1
All memory allocations freed - no leaks
```

```capture=docs/plan/notes/sqlite-guest-files-2026-11-18/captures/strace.txt
=== pager1
exit=1
% time     seconds  usecs/call     calls    errors syscall
------ ----------- ----------- --------- --------- ----------------
 62.29    1.411802           2    526671           pread64
 30.91    0.700647           4    147869           pwrite64
  2.72    0.061604          34      1801       495 unlink
  2.19    0.049674          10      4736           openat
  1.81    0.040978           2     15475        17 fcntl
  0.08    0.001707          33        51           ftruncate
  0.01    0.000132          12        11           mmap
  0.00    0.000081          40         2           rename
------ ----------- ----------- --------- --------- ----------------
100.00    2.266625           3    696616       512 total
```

The counts of every candidate, `calls` column of the `strace -c` summaries in
`captures/strace.txt`:

| file | exit | fcntl | pwrite64 | pread64 | openat | unlink | ftruncate |
|---|---|---|---|---|---|---|---|
| select1 | 0 | 1342 | 826 | 322 | 160 | 77 | |
| lock | 0 | 318 | 149 | 152 | 38 | 15 | |
| lock2 | 0 | 94 | 4 | 9 | 15 | 3 | |
| lock3 | 0 | 73 | 24 | 18 | 15 | 4 | |
| lock4 | 0 | 98 | 38 | 26 | 26 | 7 | |
| lock5 | 0 | 12 | 13822 | 23631 | 51 | 18 | 3 |
| journal1 | 0 | 84 | 61 | 31 | 25 | 11 | |
| journal2 | 0 | 237 | 894 | 1185 | 30 | 6 | 14 |
| journal3 | 0 | 71 | 20 | 57 | 23 | 7 | |
| tempdb | 0 | 48 | 32 | 39 | 16 | 5 | |
| pager1 | 1 | 15475 | 147869 | 526671 | 4736 | 1801 | 51 |

## Choice

- `select1.test`: the file the spec names first (1342 `fcntl`, 826 `pwrite64`,
  322 `pread64`, 77 `unlink`).
- `lock.test`: the most `fcntl` of the lock files (318; `lock2`, `lock3` and
  `lock4` make 94, 73 and 98), and it writes and reads (149 `pwrite64`, 152
  `pread64`). `lock5` makes 12 `fcntl` and 13822 `pwrite64`: it is a write
  test, not a locking one.
- `journal2.test`: the only journal file with many writes and reads and
  `ftruncate` (894 `pwrite64`, 1185 `pread64`, 14 `ftruncate`); `journal1` and
  `journal3` make 61 and 20 `pwrite64`, 31 and 57 `pread64` and no
  `ftruncate`.
- `pager1.test` is left out of this path-proving set: it exits 1 natively
  (2 errors out of 1373 tests, `pager1.4.7.2` and `pager1.4.8.1`), so there
  is no reference run for `Judge` to compare (no answer); it is 2c's to
  triage. `tempdb.test` (48 `fcntl`, 32 `pwrite64`) and `lock5.test` add no
  kind of call that the three chosen files do not make.

The three kinds the spec names are each in the set because the counts above
show it: a first test that reads and writes pages and takes locks, a file that
mostly locks, and a file that writes, truncates and reads back.

## Wall seconds of the chosen files

`bazel test --nocache_test_results //test/qemu:sqlite_guest_test` (the green
commit of F360), three runs on 2026-11-18, Claude Sonnet 5.5, on a host shared
with other work. Each run's three files, the `SQLITE-SUMMARY` line of each
between its `RUN` and `OK` lines (native, then through dcfs, dcfs mounted
afresh for each file; each run's whole output is `captures/green-run-N.txt`,
carriage returns removed):

Run 1:

```capture=docs/plan/notes/sqlite-guest-files-2026-11-18/captures/green-run-1.txt
[ RUN      ] Files/SqliteFileTest.DcfsMatchesNative/select1_test
SQLITE-SUMMARY file=select1.test native_seconds=0.4 dcfs_seconds=1.8 verdict=same
[       OK ] Files/SqliteFileTest.DcfsMatchesNative/select1_test (2430 ms)
[ RUN      ] Files/SqliteFileTest.DcfsMatchesNative/lock_test
SQLITE-SUMMARY file=lock.test native_seconds=0.9 dcfs_seconds=1.2 verdict=same
[       OK ] Files/SqliteFileTest.DcfsMatchesNative/lock_test (2333 ms)
[ RUN      ] Files/SqliteFileTest.DcfsMatchesNative/journal2_test
SQLITE-SUMMARY file=journal2.test native_seconds=0.1 dcfs_seconds=0.3 verdict=same
[       OK ] Files/SqliteFileTest.DcfsMatchesNative/journal2_test (525 ms)
```

Run 2:

```capture=docs/plan/notes/sqlite-guest-files-2026-11-18/captures/green-run-2.txt
[ RUN      ] Files/SqliteFileTest.DcfsMatchesNative/select1_test
SQLITE-SUMMARY file=select1.test native_seconds=0.7 dcfs_seconds=1.9 verdict=same
[       OK ] Files/SqliteFileTest.DcfsMatchesNative/select1_test (3028 ms)
[ RUN      ] Files/SqliteFileTest.DcfsMatchesNative/lock_test
SQLITE-SUMMARY file=lock.test native_seconds=0.9 dcfs_seconds=1.2 verdict=same
[       OK ] Files/SqliteFileTest.DcfsMatchesNative/lock_test (2460 ms)
[ RUN      ] Files/SqliteFileTest.DcfsMatchesNative/journal2_test
SQLITE-SUMMARY file=journal2.test native_seconds=0.1 dcfs_seconds=0.3 verdict=same
[       OK ] Files/SqliteFileTest.DcfsMatchesNative/journal2_test (519 ms)
```

Run 3:

```capture=docs/plan/notes/sqlite-guest-files-2026-11-18/captures/green-run-3.txt
[ RUN      ] Files/SqliteFileTest.DcfsMatchesNative/select1_test
SQLITE-SUMMARY file=select1.test native_seconds=0.4 dcfs_seconds=1.6 verdict=same
[       OK ] Files/SqliteFileTest.DcfsMatchesNative/select1_test (2108 ms)
[ RUN      ] Files/SqliteFileTest.DcfsMatchesNative/lock_test
SQLITE-SUMMARY file=lock.test native_seconds=1.0 dcfs_seconds=1.3 verdict=same
[       OK ] Files/SqliteFileTest.DcfsMatchesNative/lock_test (2421 ms)
[ RUN      ] Files/SqliteFileTest.DcfsMatchesNative/journal2_test
SQLITE-SUMMARY file=journal2.test native_seconds=0.1 dcfs_seconds=0.4 verdict=same
[       OK ] Files/SqliteFileTest.DcfsMatchesNative/journal2_test (573 ms)
```

The ranges over the three runs:

| file | native s | dcfs s |
|---|---|---|
| select1.test | 0.4 to 0.7 | 1.6 to 1.9 |
| lock.test | 0.9 to 1.0 | 1.2 to 1.3 |
| journal2.test | 0.1 | 0.3 to 0.4 |

The last of the three runs is the one the green commit's message quotes, with
its result lines (`COST` and `MEM` are run-qemu.sh's
measurements):

```capture=docs/plan/notes/sqlite-guest-files-2026-11-18/captures/green-run-3.txt
[  PASSED  ] 5 tests.
COST cpu_us=2153925 reads=128 writes=136 sectors_read=12890 sectors_written=2392 flushes=11 dcfs_reads=128 dcfs_writes=66 dcfs_read_bytes=6599680 dcfs_write_bytes=942080
MEM total=156564 min_avail=74244 peak_used=82320 peak_cached=52580 peak_anon=4876 peak_shmem=46500 peak_ramdisks=0 peak_shmem_other=46500 peak_slab=10056 dcfs_hwm=7576 top=run:455:7808 samples=36 up=7.17 reclaim_scans=0 slabs_scanned=0
DCFS-TEST-EXIT=0
```

```capture=docs/plan/notes/sqlite-guest-files-2026-11-18/captures/green-run-3.txt
Executed 1 out of 1 test: 1 test passes.
```
