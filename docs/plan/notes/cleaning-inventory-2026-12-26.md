# What there is to clean (2026-12-26)

The inventory (S1) and the detectors (S2) of row F995, for the classes of the
[taxonomy](cleaning-taxonomy-2026-11-18.md). Counted on main at 564de9e10.

| Class | Found | Who finds it from now on |
| --- | --- | --- |
| 1, dead references | about 45 names of files that were moved or deleted, in comments and pages outside `docs/plan/`; mended with this note | `//tools:cited_files_test`, new |
| 2, unused code | no program or library: only the file groups `//man:man`, `//third_party/linux:all_cxx_sources` and `//third_party/pynfs:all_cxx_sources`, which no other target names | nobody; see below |
| 3, duplicate code | [measured apart](duplicate-finder-2026-12-26.md) | `//tools/dedup:similar_functions_all`, a report |
| 4, duplicate documentation | not counted | the rule language, for the rules |
| 5, stale bookkeeping | about 60 slices of `docs/plan/efforts/*/AGENTS.md` that say queued, running or in review, whose row is closed or deleted; the open rows F84 and F112 wait for a `merged:` step | nobody; see below |
| 6, dead entries in lists | two reasons that named a file that is not there (`test/qemu/need_kernel_config.txt`, `tools/repo_shape_libraries.txt`); mended | each list's own check judges its entries, not its reasons |
| 7, machine hygiene | not counted: it needs the machine | Integration |
| 8 and 9, rule drift, banned patterns | not counted | the rule language and the style checks |
| 10, old artifacts | 1,732 files of notes and 1,585 rows, 554 of them deleted ones | a policy, not a check |
| 11, statuses no tool knows | 3 rows that say `reopened` inside another status | the ledger's tools |

## How it was counted

Class 1 by the new check. Class 2 by the graph of `bazel query //...`: a target
that no other names and that is no test, tool or shipped file. It sees targets,
not functions: `-Wunused` and clang-tidy see those of one file, and nothing
sees a public function that only its test calls. Class 5 by comparing the state
in each slice table with the status of the row it names.

## What is left out, and why

- No detector for class 5. The pages of `docs/plan/efforts/` are of the time
  when foremen ran efforts, and `AGENTS.md` no longer names them. Deleting them
  is cheaper than a check that keeps them true; it is Mechanization's call.
- No detector for class 2: it would have found three file groups in the whole
  tree.
- `//tools:cited_files_test` does not read `docs/plan/`, which tells what was,
  and does not see a symbol that is gone from a file that is there.
