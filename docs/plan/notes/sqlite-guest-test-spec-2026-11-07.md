# SQLite slice 2b: the guest test, spec for the author

Row F360. Design: `docs/plan/notes/sqlite-testfixture-design-2026-10-31.md`
("The production path", steps 4-5). Hoare's branch sqlite-slice2 holds nothing
unmerged (an ancestor of main, checked 2026-11-07), so 2b starts here.

## Split

- **2b-i, rootfs.** A genrule `//test/qemu:sqlite_rootfs` and a
  `--image sqlite` mode of `mkxfstests_rootfs.py` (Python is frozen, so no
  new tool): `testfixture`, Tcl's `library/`, the busybox (no mount
  wrapper: the guest test mounts dcfs itself), `test/*.test`,
  `test/*.tcl` and the data files the tests open from `@sqlite_src`. Test
  first: a host-side test that lists the image and fails when `init.tcl`, the
  fixture or a named test file is absent.
- **2b-ii, guest test.** A C++ `qemu_cc_test` over `("vdb", fstype, "1G")`
  (ext4 first) on that rootfs, using `test/qemu/guest/guest.h`. It runs a
  small named set of files (the path-proving first version, not the group
  list of 2c), each twice in one boot: native in a directory of the
  backing disk, then in a directory of the dcfs mount over the same disk (no
  mode flag on the kernel command line; the rootfs device is named by
  `dcfs_rootfs=`). It
  parses both outputs with `ParseTestfixtureOutput` and judges with `Judge`
  (`test/qemu/guest/sqlite_verdict.h`, merged in 2a); `kSameUnlisted` and
  `kDcfsFailure` fail the test and `kNoAnswer` is never a pass. It writes
  per-file wall seconds to the summary (slice 3 sets the tier from them).
  Its red case, shown before the dcfs run exists: the guest runs the native
  files, produces no dcfs result, and the test fails with `kNoAnswer`. A
  guest test that passes without a dcfs result is wrong.
- **Not staged yet (2c's).** `@sqlite_src//:test_files` and
  `stage_sqlite_tests` stage only `test/*`, but `permutations.test` and other
  files source `ext/*/test` (fts5, rtree, session): both must take those
  directories before any file that sources them runs, which is 2c's group
  list; 2b-ii's files are all under `test/`.

## Rules for the author

Test first (show the failing run); C++, no new shell
(`docs/rules/style/cpp-over-shell.md`); no timers or retry loops in checked-in
code; a difference between native and dcfs is a finding, never a rerun;
everything through `bazel_gate.py`. The first file set: `select1.test`
(already the host smoke) plus one lock file and one journal file, chosen by
measuring that each reaches the file system.
