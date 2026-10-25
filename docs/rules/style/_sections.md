# dcfs style guide

This guide **extends Google's style guides**, and our code and docs must
conform to them: [C++](https://google.github.io/styleguide/cppguide.html),
[Python](https://google.github.io/styleguide/pyguide.html) (80 columns),
[Shell](https://google.github.io/styleguide/shellguide.html) and, for
documents,
[Markdown](https://google.github.io/styleguide/docguide/style.html).
A pinned local copy of all four, rendered to Markdown, is built by
`bazel build //third_party/google_styleguide:guides` into
`bazel-bin/third_party/google_styleguide/{cpp,python,shell,markdown}.md`
(`third_party/google_styleguide/README.md`); reviewers and agents read the
relevant section there rather than rely on memory, and need no network.
<!-- rules: intro -->

Bazel files follow Bazel's BUILD style guide as buildifier enforces it. A
section here says only what adds to or narrows Google's rules, or covers
what Google does not (tests, Bazel, docs, commits). Where the tree breaks
Google style or a rule below, Appendix A counts the sites and gives a
command that finds them, for a later mechanical step. Nothing here is open:
russ settled the questions on 2026-10-07.

Derived from the tree at e680508 (2026-10-07) with step 25.1 applied (rows
it touched say so). Counts are of production
code (`dcfs/`, `bench/`, no tests) unless stated. File:line references
drift. Each rule is what most of the code does, or is in `AGENTS.md`,
`docs/design.md` or `docs/plan/process.md`, or is russ's decision.

## Precedence, and the Abseil Tips of the Week

<!-- rules: precedence -->

## 1. C++

### 1.1 Enforced mechanically

<!-- rules: 1.1 -->

### 1.2 Narrowing Google's rules

<!-- rules: 1.2 -->

### 1.3 Namespaces

<!-- rules: 1.3 -->

### 1.4 Enums

<!-- rules: 1.4 -->

### 1.5 `syscalls.h`

<!-- rules: 1.5 -->

### 1.6 Errors

<!-- rules: 1.6 -->

### 1.6b No intentional crashes

<!-- rules: 1.6b -->

### 1.6a Shape of a function that does several things

<!-- rules: 1.6a -->

### 1.7 Logging

<!-- rules: 1.7 -->

### 1.8 The dcfs invariants as code rules

The review checklist of `docs/plan/process.md`; the reviewer greps for
each.
<!-- rules: 1.8 -->

### 1.9 Comments and documentation standards

<!-- rules: 1.9 -->

### 1.10 One abstraction over variants; branching is discouraged

<!-- rules: 1.10 -->

### 1.10a Every branch names its reachable cause; no code for the impossible

<!-- rules: 1.10a -->

### 1.11 No timers

<!-- rules: 1.11 -->

### 1.12 No retry loops

<!-- rules: 1.12 -->

### 1.13 Rely on library defaults, and test the ones we rely on

<!-- rules: 1.13 -->

## 2. Tests

<!-- rules: 2 -->

## 3. Bazel

<!-- rules: 3 -->
<!-- rules: one-copy-of-each-library -->
<!-- rules: third-party-unmodified -->

## 4. Shell

<!-- rules: 4 -->

## 5. Python

<!-- rules: 5 -->

## 6. TLA+

<!-- rules: 6 -->

## 7. Docs and commits

<!-- rules: 7 -->

## 8. No test-only things in production code

<!-- rules: 8 -->

## Appendix A: Convergence

Sites that break Google style or a rule above, as of e680508 plus step 25.1. Run each
command from the repository root in bash. Rows marked (new) come from the
2026-10-07 decisions. Google rules surveyed: formatting, includes,
`using namespace`, `typedef`, `thread_local`, exceptions, casts, naming,
header guards, `explicit` constructors, macros; for shell, indent, line
length, shebang, `main`, `[[`, backticks; for Markdown, headings, bullets,
fences, line length, whitespace; for Python, line length and indentation
(row P2). Other rules (the other Google Python rules, shellcheck findings,
quoting) were not surveyed.

| # | Rule | Count | Find them |
|---|---|---|---|
| C3 | Google: 80 columns | 92 lines in 28 files (`backing.cc` 12, `metadata_cache_test.cc` 9, `dir_cache_fs.cc` 7), as of e680508 plus step 25.1 | `grep -rnE '^.{81,}$' dcfs bench tools --include='*.cc' --include='*.h' --include='*.c'` |
| C4 | Google/clang-format include blocks and order | 16 out-of-order lines in 10 files (`backing.cc`, `errno.cc`, `fd.cc`, `main.cc`, `syscalls.cc`, `syscalls.h`, 4 tests); 37 files have one `<...>` block where Google has C and C++ headers apart (26 files have two or more); clang-format settles both | `LC_ALL=C awk 'FNR==1{p=""} /^#include/{if(p!=""&&$0<p)print FILENAME":"FNR": "$0;p=$0;next}{p=""}' $(git ls-files 'dcfs/*.cc' 'dcfs/*.h')` |
| C11 | Google shell: 2-space indent, no tabs (4) (7.6) | 48 scripts use tabs (all guest scripts but a few wrappers, most host scripts); 4 use spaces and conform (`formal/trace_validate.sh`, `tools/smoke_readonly.sh`, `tools/format.sh`, `.github/ci/osv.sh`), as do the new `third_party/alpine/*.sh` | `grep -lP '^\t' $(git ls-files '*.sh' test/qemu/guest/init)` |
| SH1 | Host-side scripts are bash (4) (7.6) | 19 of 26 host-side scripts are `#!/bin/sh` (`third_party/*` build and smoke helpers, `test/qemu/scripts/`, `tools/`); each becomes `#!/bin/bash` with `set -euo pipefail` (all 19 already have `set -eu`) | `grep -L '^#!/bin/bash' $(git ls-files '*.sh' \| grep -v test/qemu/guest/)` |
| SH2 | Google shell: 80 columns (4) (7.6) | 246 lines over 80 in 48 scripts (measured with a tab as 2 columns; 375 lines in 54 scripts with a tab as 8) | `grep -nE '^.{81,}$' $(git ls-files '*.sh')` after expanding tabs (`expand -t2`) |
| SH3 | A script with functions has `main` (4) (7.6) | 40 scripts define functions, 0 define `main` | `grep -L '^main()' $(grep -lE '^[a-z_]+\(\) \{' $(git ls-files '*.sh'))` |
| SH4 | Bash scripts use `[[ ]]`, not `[ ]` (4) (7.6) | 9 `[ ... ]` tests in 2 bash scripts: `.github/ci/prepare.sh` 7, `.github/ci/test.sh` 2 | `grep -nE '(^\|[^[])\[ ' .github/ci/*.sh` |
| SH5 | shfmt formatting and shellcheck clean (4) (7.6) | not pinned, not run; the number of findings is unknown (no backtick command substitution: 0 of 63 scripts) | after pinning: `bazel test //tools:format_test` |
| D1 | Markdown: fenced blocks declare a language (7) | 37 bare fences in 12 files (`README.md` 11, `test/qemu/README.md` 8, `tools/sbom/README.md` 3, `third_party/*` 12, `docs/design.md` 2, others) | `grep -rnE '^[`]{3}$' $(git ls-files '*.md' \| grep -v docs/plan/)` (opening and closing fences both match: halve) |
| D2 | Markdown: 80-column wrap (7) | 21 prose lines over 80 in 9 files outside `docs/plan/` (`formal/README.md` 11, `test/qemu/README.md` 2, 7 `third_party` READMEs/`tools/sbom/README.md` 1 to 2 each); tables, headings, links exempt | `grep -nE '^.{81,}$' $(git ls-files '*.md' \| grep -v -e docs/plan/ -e .claude/) \| grep -v -e '\|' -e http -e '^[^:]*:[0-9]*:#'` |
| C13 | BUILD list elements indented 4 (buildifier) | 292 lines at 6 spaces, all in `dcfs/BUILD.bazel` | `grep -cP '^      \S' dcfs/BUILD.bazel` |
| C15 | Guest helpers shared in `lib.sh` | duplicated: `cleanup` 25, `normalize_stat` 5, `populate_tree`/`run_pass`/`expect_fail` 4 each, `start_daemon` 3, six more 2 each | `grep -hE '^[a-z_]+\(\) \{' test/qemu/guest/*.sh \| sort \| uniq -c \| sort -rn` |
| P1 | Google Python: 80 columns (5) | 47 lines over 80: `sbom.py` 24, `sbom_test.py` 23 | `grep -nE '^.{81,}$' $(git ls-files '*.py')` |
| P2 | Google Python 3.4: 4-space indent (`rule-google-is-law`) | about 21 Python files have lines indented 2 spaces, among them the agent tools `review_findings.py`, `foreman.py`, `gemini_watchdog.py` and their tests in `tools/agents/`; `model_chain.py` and its test (step 25.85) use 4. The grep locates files, it does not count exactly: it also matches a 2-space continuation line in a 4-space file | `git ls-files '*.py' \| xargs grep -lP '^  \S'` |
| N1 | Flat `dcfs`: remove `dcfs::cache` (1.3) (new) | 3 declarations (`metadata_cache.h/.cc/_test.cc`); 673 `cache::` uses (407 production) in 20 files. Clash if flattened: `ParentOf` (same parameters as `backing::ParentOf`, differing only in return type), `SetXattr`, `RemoveXattr` all also exist in `backing` (3 names: rename one side first) | `grep -rn 'namespace cache\|cache::' dcfs bench \| wc -l` |
| N2 | Remove `dcfs::backing`: it folds into `dcfs` as free functions; the three clashing pairs get distinguishing names (e.g. `BackingSetXattr`); a wrapper class only if the clashes prove to be more than those three and renaming reads worse | 3 declarations; 147 uses (138 production) in 15 files; clashes: `ParentOf`, `SetXattr`, `RemoveXattr` (same 3 names as N1) | `grep -rn 'namespace backing\|backing::' dcfs bench \| wc -l` |
| N3 | Remove `dcfs::testonly` | 8 declarations (all in `dcfs/testonly/`); 4 uses | `grep -rn 'namespace testonly\|testonly::' dcfs bench` |
| N4 | `sqlite3::` never `dcfs::sqlite3::` or `using` (1.3) | `dcfs::sqlite3` stays (exception): 3 declarations (`sqlite.h/.cc`, `sqlite_test.cc`), 104 `sqlite3::` uses (62 production) in 13 files are fine; 1 `using sqlite3::Statement;` to drop (`metadata_cache.cc:37`) | `grep -rn 'dcfs::sqlite3::\|using .*sqlite3' dcfs bench` |
| N5 | Remove `dcfs::events` | 2 declarations (`protocol_events.h`); 182 uses (164 production) in 7 files; generic names (`Request`, `Op`, `Ino`) become dcfs-wide; no clash found | `grep -rn 'namespace events\|events::' dcfs bench \| wc -l` |
| N6 | Remove `dcfs::internal` | 2 declarations (`ret_check.h`, `sqlite.h`); 9 uses; helpers would need distinct names (`RetCheck*`, `IsOptional`) | `grep -rn 'namespace internal\|internal::' dcfs` |
| N7 | `syscalls::` never `dcfs::syscalls::` or `using` | 0 code sites (1 in a comment: `backing.h:33`); the 188 `syscalls::` uses (98 production) are fine | `grep -rn 'dcfs::syscalls::\|using .*syscalls' dcfs bench` |
| F1 | `//tools:format_test` (small) in check mode (1.1) (new) | does not exist | `bazel query //tools:format_test` |
| F2 | Pinned clang-format, buildifier, shfmt, shellcheck | none in `MODULE.bazel`, none on the host (phase 7 LLVM toolchain; shfmt and shellcheck in 7.6) | `grep -n 'clang\|buildifier\|shfmt\|shellcheck' MODULE.bazel` |
| F3 | `bazel run //tools:format` | the formatter is the pinned clang-format and `//tools:format_test` fails on an unformatted file (7.6a) | `bazel test --config=fast //tools:format_test` |
| F4 | `.githooks/pre-commit` (opt-in) | does not exist | `ls .githooks` |
| F5 | `tools/*.c` reformatted | 2,537 tab-indented lines (`fhtest.c`, `testutil.c`) | `grep -lP '\t' tools/*.c` |
| F6 | `layering_check` and `misc-include-cleaner` | no `.clang-tidy`, no `layering_check` in `.bazelrc` (phase 7) | `ls .clang-tidy; grep -n layering .bazelrc` |
