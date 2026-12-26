# Which check reads which C++, 2026-12-26

Written for F82, whose text asks for "an inventory of every mechanical check
with the targets or paths each covers and each one it skips, and why". russ,
2026-10-24: "Scan every binary with every check, where applicable." Read from
the BUILD files, the matchers and `tools/repo_shape.py`, not from a run.

## The checks that read C++

| Check | What it reads | What it leaves out, and why |
|---|---|---|
| Compiler warnings, `-Weverything -Werror` (`.bazelrc`) | every C and C++ file we compile | external repositories |
| `//tools:format_test` | every C++ file of the tree (`TREE_CPP_FILES`, held against `git ls-files`) | carried copies (`tools/carried_copies.txt`) |
| clang-tidy and the matchers, `//tools:style_checks_test` | every `.cc` and `.h` of a package that calls `style_findings_here()` | the packages of the next table; every `.c` file; code under some local defines (below) |
| `//tools:approved_macros_test` | `dcfs/`, `bench/`, `tools/`, `test/qemu/` (`repo_shape:scan_covers_cxx`) | the matchers' fixtures; `third_party/` |
| `repo_shape:waiting_loops` | every `.c`, `.cc` and `.h` of the tree | unmodified carried copies |
| `repo_shape:no_test_only_comments` | `dcfs/` and `bench/`, no tests | the rule is about production code |
| `//tools:banned_symbols_test` | `//dcfs:main` and the libraries it links | every other program (below) |

## Nothing new can fall outside

`repo_shape:style_findings_last` refuses a BUILD file that declares a C++
target and neither calls `style_findings_here()` nor is listed, with a reason,
in `tools/repo_shape_style_uncovered.txt`, a list that only shrinks. That is
the check F82 asks for ("so a new target cannot fall outside"). The list today:

| Package | Why | Row |
|---|---|---|
| `third_party/pynfs` | ours; 56 findings to fix | F1531 |
| `third_party/xfstests` | stand-in headers that keep xfsprogs' names | F1532 |
| `third_party/sqlite_src`, two under `tools/kernel_bugs` | C only | F1574 |
| `tools/style_matchers`, `tools/warnings` | fixtures that are wrong on purpose | none needed |

`tools/dedup` and `tools/mutation` hold one fixture each and no program.

## Matchers that skip a file they could read

A matcher reads what its `ours` covers: `dcfs`, `tools`, `bench`, `test/qemu`
and our part of `third_party`. Thirteen of the matcher files name files or
kinds of file as well. These exclude the one place that must do the thing
(`raw_syscall`, `thin_syscall_twin`, `backing_access`, `raw_fd_access`,
`status_without_builder`, `function_names`), or tell tests from production
(`check_in_production`, `friend_of_testonly`, `absent_value_default`).
`program_output` skips `test/qemu/testdata/`.

## What is left

1. **C files**: ten, 6,024 lines, of which `tools/base/testutil.c` is 3,472
   and `test/qemu/crash_states.c` 1,437. No matcher and no clang-tidy check
   reads them, and Abseil has no C interface, so the printf ban cannot hold
   there. Becoming C++ is the way in (F1574 item 2). `tools/base/fhtest.c` is
   copied from elsewhere and stays as it is.
2. **Local defines**: one target is analysed for each list of sources, so an
   arm that only another target compiles may not be read. Six defines have
   such arms: `DCFS_INSTRUCTION_COUNTS`, `DCFS_FAILED_RESTORE`,
   `DCFS_TRACED_SUITES` and `DCFS_CRASH_DURING_RECOVERY` in
   `dcfs/dir_cache_fs_test.cc`, `DCFS_NO_JOURNAL` and
   `DCFS_DAEMON_IS_DYNAMIC` in guest tests (F1574 item 3).
3. **`banned_symbols_test` reads the daemon alone.** The printf and libc
   string functions no longer need it: `program_output` and `banned_libc`
   read the source of every program we write. What the symbol scan adds is
   the libraries a program links, which matters for the daemon, whose rules
   on timers and allocation are not those of a test. Proposed: leave it so.
