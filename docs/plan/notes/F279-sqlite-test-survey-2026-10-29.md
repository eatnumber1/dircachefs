# F279: SQLite's test suite as a dcfs test (survey)

Researched by: qwen3.8-27b on yubaba (yubaba/qwen3.8-27b), sections A, B and C
(lane-14/.review/F279-survey-A, F279-survey-B, F279-survey-C), with the header
and checks below by foreman-6 (claude-haiku-5-5).

Fact-checked by: claude-haiku-5-5 (cross-family; F279-factcheck-claude)

## Question

Which test groups of SQLite's Tcl testfixture suite reach the filesystem
(locks, shared memory, fsync, truncate, rename, unlink, large offsets) versus
the in-memory test VFSes; the veryquick and full sizes and runtimes the
sources state; how testfixture and Tcl build from SQLite's canonical source;
and how the test's SQLite stays separate from dcfs's. This note answers only
the survey. Nothing is built.

## Source and its verification

The source is SQLite 3.53.4, the canonical archive sqlite-src-3530400.zip,
fetched from the sqlite.org 2026 directory (a zip, which research_check cannot
read, so its facts are local measurements, not cited numbers). Local
measurement: 14557315 bytes; SHA3-256
b834d474b9b393d85a9e3ee4cc11f1329e007e9376a424ee740796f5c4bda3a8. It is
extracted under lane-14/.review/sqlite-src-3530400/sqlite-src-3530400/ as
data; nothing was built or run from it.

- Identity: the pinned amalgamation's `sqlite3.h` (Bazel external,
  sqlite3+/sqlite3.h line 151) defines SQLITE_SOURCE_ID as
  `2026-07-24 19:02:57` followed by the hash
  bf7c7f30031888f4e796e429ab3978879485813aaca6f641c7b33e4e09459bcc.
  The tree's `manifest.uuid` is
  `bf7c7f30031888f4e796e429ab3978879485813aaca6f641c7b33e4e09459bcc`. They
  match.

- Files: 2,205 of 2,205 `F` lines in `manifest` hash (SHA3-256) to the
  extracted bytes, with 0 mismatches and 0 missing
  (lane-14/.review/F279-verify/verify-result.txt).

- Open, recorded and not chased: the manifest file's own SHA3-256
  (3a9c3e75...) does not equal `manifest.uuid`. This is a Fossil
  artifact-format detail (which bytes the artifact hash covers); it does not
  bear on the file hashes above.

- No published checksum for 3.53.4 was found: sqlite.org's download page lists
  only 3.54.1.

## Findings with file:line

Note on citations: the SQLite tree is an untracked archive, so research_check
cannot check its `file:line` citations. They are checked by the fact check
(claude-haiku-5-5) instead.

## Findings with file:line (all under test/ unless noted)

### Filesystem-facing test groups (section A, spot-checked)

| feature | example file:line | real or test VFS |
|---|---|---|
| unix-excl locking (fcntl locks on real files) | unixexcl.test:45 (`-vfs unix-excl`); sysfault.test:95 | real (unix-excl) |
| WAL -shm file | walpersist.test:34 (`file exists test.db-shm`) | real; test VFS in wal2.test:1009 (`tvfs shm`), walnoshm.test:22 |
| mmap | mmap1.test:54 (`PRAGMA mmap_size = 67108864`) | real |
| fsync | sync.test:13, sync.test:51 (`PRAGMA fullfsync=OFF`) | real |
| truncate | walpersist.test:72 | real |
| unlink (fault-injected unlink on the unix VFS) | oserror.test:118 | real, fault-injected |
| rename | UNVERIFIED as a test (see below): os_unix.c:7686 only | — |
| locking_style | lock5.test:20 names the macro SQLITE_ENABLE_LOCKING_STYLE in a comment; lock5.test:21-25 open `-vfs unix-none` and return if it fails | real (unix-none) |

Test VFS (src/test_vfs.c) is reached through the `testvfs` Tcl command, e.g.
wal2.test:64, walsetlk2.test:36, pager2.test:19, zerodamage.test:51.

**Rename.** A grep over `src/*.c src/*.h` for `rename(`, `renameat(` and
`osRename(` finds one call: `src/os_unix.c:7686`,
`if( rename(tPath, cPath) ){`, in the dotfile-locking breaklock path. No other
rename call exists in src/. SQLite's journal and WAL never rename, so the
suite cannot exercise dcfs's rename path through its own journal or WAL.
Consequence: dcfs needs its own rename tests. Whether any test drives
os_unix.c:7686 is UNVERIFIED; the rename row above stays UNVERIFIED for that
reason.

**locking_style.** The file exists (test/lock5.test). The gate is the
unix-none VFS open at lines 21-25; the macro is named only in the comment at
line 20. The "0 files" count from the first grep was a grep miss on the
literal word, not an absence.

### veryquick and full (section B, counted)

- veryquick is defined at permutations.test:193-200: "Runs in minutes on a
  workstation." (line 194). Its file set is allquicktests minus
  `*malloc*`, `*ioerr*`, `*fault*`, `*bigfile*`, `*_err*`, `*fts5corrupt*`,
  `*fts5big*`, `*fts5aj*`, `*rbucrash*`
  (lines 198-199). The comment at veryquick.test:7-9 says the omission cuts
  the run time "by about 75%".

- full is defined at permutations.test:270-276 ("Takes a long time." line
  271), and runs the whole alltests set. It has no runtime statement in the
  sources: UNVERIFIED.

- Counted by reading the definitions
  (lane-14/.review/F279-verify/veryquick_count.py; output
  veryquick-count.txt). The count mirrors test_set (permutations.test:60-80)
  and the exclusion blocks: alltests 1,457 after its 13-entry exclusion
  (permutations.test:110-115), allquicktests 1,371 after its 89-entry
  exclusion (permutations.test:117-147), veryquick 1,238, full 1,457. These
  counts are computed by a Python mirror of Tcl's array-unset semantics, not
  by running Tcl, so they are read counts, not run counts.

### testfixture and Tcl build (section C, spot-checked)

- TESTFIXTURE_FLAGS: main.mk:1779-1792
  (`-DSQLITE_TEST=1 -DSQLITE_CRASH_TEST=1`, `-DSQLITE_CORE`, and others).

- Build rule and sources: main.mk:1794-1797 (TESTSRC, tclsqlite-ex.c, and
  sqlite3.c under the amalgamation). USE_AMALGAMATION defaults to 1
  (main.mk:221, 1774-1777); the amalgamation path compiles sqlite3.c directly.

- Tcl version: has_tclsh85 at main.mk:1006-1008 runs `tool/cktclsh.sh 8.5`;
  cktclsh.sh:4,7 print "requires tclsh 8.5 or later" when the version is
  lower.

- Tcl is canonical, not in-tree: TCLSH_CMD ?= tclsh (main.mk:97-99). In-tree
  JimTCL is for codegen only (main.mk:101-126). configure:4 and
  autosetup/autosetup-find-tclsh:7-14 can build a bootstrap jimsh0 to
  configure without a system Tcl. autosetup/sqlite-config.tcl:1908-1909 says
  TCLSH_CMD never refers to jimtcl.

- The testdir default is `testdir` (test/tester.tcl line 391, and lines
  496-503); options at tester.tcl lines 378-391 and 443-484.

- UNVERIFIED: the contents of a system tclConfig.sh; the TESTSRC2 tail
  (main.mk:847+); tester.tcl beyond line 509.

## Repository facts

- SQLite is a Bazel module: MODULE.bazel:5
  `bazel_dep(name = "sqlite3", version = "3.53.4", repo_name="sqlite")`.

- dcfs uses it through the `sqlite` cc_library at dcfs/BUILD.bazel:103-106
  (`srcs = ["sqlite.cc"]`, `hdrs = ["sqlite.h"]`), visible only to
  `//dcfs/testonly:__pkg__` (dcfs/BUILD.bazel:104), with the dependency
  `"@sqlite//:sqlite3"` at dcfs/BUILD.bazel:121.

- formal/durability.tla:9 cites "step 12.14, checked against SQLite by
  sqlite_durability_test".

## Answer

- The suite's filesystem-facing groups are real-file tests: unix-excl locks,
  WAL -shm, mmap, fsync, truncate and fault-injected unlink. The test VFS
  covers shm and fault cases. The suite does not rename (one breaklock call),
  so dcfs needs its own rename tests.

- veryquick is 1,238 files (read count) and "minutes"; full is 1,457 files and
  has no stated runtime.

- The testfixture builds from the canonical tree with a Tcl 8.5 or later
  tclsh; configure can bootstrap its own jimsh0 for configuration only. A
  hermetic Tcl for Bazel is not decided here (UNVERIFIED).

- The test's SQLite should stay the pinned BCR amalgamation (3.53.4, identity
  verified above), separate from dcfs's dcfs/BUILD.bazel `sqlite` target.

## Not built

No target, test, BUILD or MODULE change. The differential large-tier guest
test is a later step.

## Fact check (claude-haiku-5-5, cross-family, read-only)

Summary: lane-14/.review/F279-factcheck-claude/summary.md; VERDICT: PASS. -
Rename: supported. src/ holds one rename call, os_unix.c:7686. Whether a test
drives it is not settled by the search; the note keeps it UNVERIFIED. -
veryquick and full: supported as to the lists (13-entry block at
permutations.test:110-115; 89-entry block at 117-147; veryquick patterns at
198-199; full at 270-276). Totals not recounted by the checker. -
locking_style: supported; the gate is the VFS open (see above). - full
runtime: supported; the only statement is "Takes a long time."
(permutations.test:271). - Identity: the tree side (manifest.uuid) is
supported; the pinned sqlite3.h side is outside the tree, and was checked by
foreman-6 at Bazel external sqlite3+/sqlite3.h line 151 (see the header). -
Not checked by the fact check: the main.mk, tester.tcl, cktclsh.sh and
autosetup citations, the dcfs/BUILD citations, formal/durability.tla:9, and
the "about 75%" claim.

