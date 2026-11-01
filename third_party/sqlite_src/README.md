# SQLite's source tree (pinned), for its own test fixture

Why (F279, `docs/plan/notes/sqlite-testfixture-design-2026-10-31.md`): SQLite's
Tcl test suite is the most thorough client of file system semantics there is
(locks, WAL shared memory, mmap, fsync, truncate, hot journals, sparse
offsets). `testfixture` is the program that runs it, and it builds from the
canonical source tree, not from the amalgamation alone.

The pin: `sqlite-src-3530400.zip` from sqlite.org's 2026 directory, SQLite
3.53.4. sqlite.org publishes no checksum for it (its download page lists only
the current release), so the sha256 in `MODULE.bazel` is our own measurement
of a fetch on 2026-10-31; the zip's SHA3-256 is the survey's
(`F279-sqlite-test-survey-2026-10-29.md`: `b834d474...3a8`), which it also
checked against every `F` line of the tree's `manifest`.

This is not dcfs's SQLite. dcfs links `@sqlite` (the BCR amalgamation,
`dcfs/BUILD.bazel`); this tree builds only test programs, `testonly`, and
nothing under `//dcfs` can depend on it. `identity_test` ties the two pins: the
tree's `manifest.uuid` must be the hash `@sqlite`'s `SQLITE_SOURCE_ID` ends
with.

What is here:

- `BUILD.sqlite_src`: the overlay for `@sqlite_src`. The tools main.mk builds
  with the build compiler (`lemon`, `mksourceid`, `mkkeywordhash`), `:generated`
  (`gen_sources.py` under the Tcl of `third_party/tcl`), and `:testfixture`:
  main.mk's `TESTFIXTURE_SRC` with `USE_AMALGAMATION=1` (`main.mk:1770-1801`),
  statically linked.
- `gen_sources.py`: the steps of `main.mk` that produce `sqlite3.h`, `parse.c`,
  `opcodes.h`, `keywordhash.h`, `pragma.h`, `tclsqlite-ex.c`, `fts5.c` and the
  amalgamation `sqlite3.c`, in make's order, without make (not hermetic).
  Left out: `src-verify` (a check that the sources are consistent, not an
  input) and the files only the shell, the library and the other tools need.
  Its output was compared, in a one-off run on 2026-10-31 (host `cc` and a
  configure-built Tcl, outside Bazel), with the files `make -f main.mk` writes
  from the same tree: `sqlite3.h`, `tclsqlite-ex.c`, `opcodes.h`, `parse.h`,
  `keywordhash.h` and `pragma.h` are byte-identical, and `sqlite3.c` differs
  in one comment only (6 lines of its header): make runs `src-verify`, which
  puts the Fossil check-in id there, and `gen_sources.py` does not, so the
  header says the origin is unknown. The identity of the tree is `identity_test`'s.
- `lists.bzl`: `SRC`, `TESTSRC` and `TESTFIXTURE_FLAGS` of `main.mk`.
  `lists_test` compares them with the pinned `main.mk`.
- `sqlite_cfg.h` is written by hand in `gen_sources.py`: the `HAVE_` macros
  autosetup's configure writes for Linux with glibc. A bound: another macro
  set could change which code paths the fixture takes.
- `identity_test`, `testfixture_test` (the fixture reports the pinned version
  and runs `select1.test` to zero errors, on the host).

## Regenerating the lists

On a re-pin, `lists_test` names what differs. Copy the new values: `SRC` and
`TESTSRC` as `$(TOP)/` paths without the prefix (`SRC` less the generated files,
which go in `GENERATED_SRC`), and the flags as the Makefile expands them.
The group list of the guest test (`test/qemu/guest/sqlite_groups.txt`) is
regenerated too (slice 2).
