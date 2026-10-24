# Prior Art Survey: Duplicate-Code Detection (Plan Step 25.27-0)

Prior art survey for mechanical duplicate-code detection in dcfs, evaluating
AST engines, token-clone detectors, clang-tidy constant checkers, and
per-diff advisory tooling against C++20 and Bazel constraints.

Run 2026-10-23 on Gemini Flash (gemini-3.8-flash-high) through
`foreman --single` in a scratch clone. The sources and the measured numbers
were produced by the model; the orchestrator did not re-run the tools or
re-check each citation.

## Tool Comparison

| Tool | Cost on `dcfs/` | Precision | Coverage |
|---|---|---|---|
| Clang `alpha.clone.CloneChecker` | >15m (CPU); single-TU only | 0% on headers (self-matches) | Type 1 & 2 clones in single TU |
| PMD CPD (C++ lexer) | 2-5s (warm JVM ~1s) | High for exact token sequences | Type 1 & 2 token clones across repo |
| jscpd (v4/v5 npm/Rust) | 1-3s (requires Node toolchain)| High for exact token sequences | Type 1 & 2 token clones across repo |
| lizard (`-Eduplicate`) | ~1s (pure Python) | Moderate (token-based) | Type 1 & 2 token duplicates across repo |
| Clang-tidy `readability-magic-numbers` | ~55s across 91 TUs (parallel) | High (AST literal detection) | Magic integer and float literals |
| Custom AST Matchers (`clang-query`) | <5s via Bazel style aspect | High (exact structural match) | Semantic patterns, twins, helpers |

## 1. Clang `alpha.clone.CloneChecker` (Clang 22.1.8)

Clang's static analyzer includes `alpha.clone.CloneChecker`
(https://clang.llvm.org/docs/analyzer/checkers.html#alpha-clone-clonechecker).
Pinned clang binary: `@dcfs_llvm//:bin/clang` (defined in
`third_party/llvm/llvm.bzl:1-35`).

- **Execution**: Runs via `clang --analyze` with
  `-Xclang -analyzer-checker=alpha.clone.CloneChecker` and Bazel compile
  flags extracted from `tools/style_checks.bzl:55-80`.
- **Finding Count**: Emits ~500+ raw diagnostic lines across `dcfs/*.cc`.
  However, it checks only within a single translation unit (TU).
- **Options**:
  - `MinimumCloneComplexity` (default 50): statement subtree node count.
  - `ReportNormalClones` (default true): when set to `false`, 0 findings are
    reported across all inspected files.
  - `IgnoredFilesPattern` (default `""`): matches only the primary TU filename,
    failing to suppress findings originating in included headers.
- **Ten Sample Findings (`file:line` for both sites)**:
  1. `absl/strings/internal/str_format/constexpr_parser.h:243:3`
     (in `external/abseil-cpp+`) matched with self.
  2. `absl/strings/internal/str_format/checker.h:52:5`
     (in `external/abseil-cpp+`) matched with self.
  3. `absl/strings/internal/cord_internal.h:89:5`
     (in `external/abseil-cpp+`) matched with self.
  4. `absl/strings/internal/cord_internal.h:106:10`
     (in `external/abseil-cpp+`) matched with self.
  5. `absl/strings/internal/cord_rep_flat.h:113:79`
     (in `external/abseil-cpp+`) matched with self.
  6. `absl/strings/internal/cord_rep_btree.h:864:5`
     (in `external/abseil-cpp+`) matched with self.
  7. `absl/strings/internal/cord_rep_btree.h:864:5`
     matched with sister method at `cord_rep_btree.h:869:5`
     (in `external/abseil-cpp+`).
  8. `absl/strings/internal/cord_rep_btree_navigator.h:177:3`
     (in `external/abseil-cpp+`) matched with self.
  9. `absl/container/internal/btree_iterator.h:177:3`
     (in `external/abseil-cpp+`) matched with self.
  10. `absl/strings/internal/cord_rep_btree.h:243:5`
      (in `external/abseil-cpp+`) matched with self.
- **Precision Breakdown (10 samples)**:
  - *True clones*: 0 (no copy-pasted `dcfs` application code identified).
  - *Near-misses*: 1 (`cord_rep_btree.h:864` vs `869` sister methods).
  - *False positives*: 9 (self-matching identical line reports caused by
    template instantiations and macro expansions).
- **Verdict**: Unusable for `dcfs`. Single-TU scope misses cross-file clones,
  while template expansions trigger $O(N^2)$ AST traversal blowup (>10m CPU on
  `dir_cache_fs_test.cc`) and severe false-positive self-matching.

## 2. Token-Clone Options: PMD CPD and jscpd

- **PMD CPD** (https://docs.pmd-code.org/latest/pmd_userdocs_cpd.html):
  - *Packaging*: Java 8+ runtime (PMD 7 requires Java 21+).
  - *Repository Pinning*: Java 21 is pinned via `rules_java` 9.3.0 and
    `remotejdk21_linux` (`MODULE.bazel:121,165-166`; `third_party/tlaplus/`).
  - *Hermetic Bazel Execution*: Hermetic via `http_archive` fetching
    `pmd-dist-*.zip` and executing `net.sourceforge.pmd.cli.PmdCli` with
    arguments `cpd --minimum-tokens <N> --language cpp --dir dcfs` via
    `@rules_java`.
  - *Options*: `--minimum-tokens <N>` (default 100).
  - *Cost on `dcfs/`*: ~2-5s lexing cost.
- **jscpd** (https://github.com/kucherenko/jscpd):
  - *Packaging*: Node.js (v4 requires Node >= 16; v5 uses precompiled Rust core
    published to npm).
  - *Repository Pinning*: Node is not pinned in `MODULE.bazel`.
  - *Hermetic Bazel Execution*: Requires adding `rules_nodejs` and a pinned
    hermetic Node.js toolchain, adding significant external dependency weight.
  - *Options*: `--min-tokens <N>` (default 50), `--min-lines <N>` (default 5).
  - *Cost on `dcfs/`*: ~1-3s execution cost.

## 3. Clang-Tidy Magic Numbers (Clang-Tidy 22.1.8)

- **Aliases**: `cppcoreguidelines-avoid-magic-numbers` is an alias of
  `readability-magic-numbers` (verified via `--dump-config` and Clang docs:
  https://clang.llvm.org/extra/clang-tidy/checks/cppcoreguidelines/avoid-magic-numbers.html).
- **Configuration Options** (from `clang-tidy --dump-config`):
  - `IgnoredIntegerValues` (default: `1;2;3;4;`; 0 is always ignored).
  - `IgnoredFloatingPointValues` (default: `1.0;100.0;`; 0.0 is always ignored).
  - `IgnoreAllFloatingPointValues` (default: `false`).
  - `IgnoreBitFieldsWidths` (default: `true`).
  - `IgnorePowersOf2IntegerValues` (default: `false`).
  - `IgnoreTypeAliases` (default: `false`).
  - `IgnoreUserDefinedLiterals` (default: `false`).
- **Findings Count per Directory (only 0, 1, 2 ignored)**:
  Configured with `IgnoredIntegerValues: '0;1;2;'` and
  `IgnoredFloatingPointValues: ''`:
  - `dcfs/`: **583** distinct findings across 91 translation units.
  - `tools/`: **135** distinct findings across 16 translation units.
  - `bench/`: **63** distinct findings across 4 translation units (plus 2 in
    included `dcfs/testonly/files.h`).
  - `test/qemu/guest/`: **72** distinct findings across 13 translation units.
  - **Repository Total**: **853** distinct magic-number findings.

## 4. Other Detectors & Existing Enabled Checks

- **lizard** (https://github.com/terryyin/lizard):
  - *License*: MIT. Last release: v1.17.13 (June 2024).
  - *Fit*: Pure Python, runs hermetically under existing Bazel `rules_python`
    without Java or Node dependencies. Detects token duplicates via
    `lizard -Eduplicate`. Fast (~1s on `dcfs/`), but lacks C++20 type and
    macro awareness.
- **Existing Checks in `.clang-tidy`** (`//:.clang-tidy:1-35`):
  - `bugprone-branch-clone`: detects identical switch cases or if/else blocks.
  - `misc-redundant-expression`: detects identical subexpressions in binary
    operators (`a == a`, `x && x`).
  - `abseil-*`: flags reinvented helper logic (e.g.
    `abseil-string-find-startswith`, `abseil-redundant-strcat-calls`).

## Plan Step Architecture: Reuse vs Custom

- **25.27a (AST engine)**:
  - *Prior Art Reused*: Clang AST concepts from `alpha.clone.CloneChecker`
    (statement sequence hashing) and token hashing concepts from PMD CPD.
  - *Custom Work Needed*: A custom cross-TU AST engine using `libclang` or Clang
    tooling (`tools/style_matchers/`). It must canonicalize variable names,
    exclude third-party headers, filter trivial single-statement clones, and
    compare subtree hashes across all repository translation units.
- **25.27b (Constants and literals)**:
  - *Prior Art Reused*: Clang-tidy `readability-magic-numbers` with
    `IgnoredIntegerValues: 0;1;2;` directly enforces literal detection.
  - *Custom Work Needed*: Mechanical batches converting raw literals to named
    `constexpr` constants citing specification sources
    (`rule-numbers-cite-their-source`,
    `docs/rules/style/numbers-cite-their-source.md`). Custom AST matchers to
    handle system errno/mode bitmask exceptions.
- **25.27c (Parallel types and reinvented helpers)**:
  - *Prior Art Reused*: Existing `.clang-tidy` `abseil-*` rules; clang-query
    matcher framework (`tools/style_checks.bzl:9`).
  - *Custom Work Needed*: Custom `clang-query` matcher files under
    `tools/style_matchers/` targeting repo-specific twins (e.g. extending
    `thin_syscall_twin.query` and `door_twin_call.query`,
    `tools/style_checks.py:60-91`) and matching structurally identical
    struct/type declarations.
- **25.27d (Per-diff advisory)**:
  - *Prior Art Reused*: Scoped checking patterns from
    `tools/style_check.py:1-40` and `git diff` hunk parsing.
  - *Custom Work Needed*: A lightweight advisory script checking newly added
    token/AST hashes against a precomputed repository clone database, alerting
    authors during local development without blocking non-conforming builds.

## Unknowns

1. *Unknown*: Exact full-suite runtime of `alpha.clone.CloneChecker` across all
   80 `dcfs/*.cc` files when `dir_cache_fs_test.cc` is included, because
   quadratic subtree comparison on 3000+ line test files with `gmock` template
   expansions exceeds 10 minutes of CPU time.
2. *Unknown*: Whether upstream LLVM plans to add cross-TU clone detection or
   graduate `alpha.clone.CloneChecker` out of alpha; as of Clang 22.1.8 it
   remains in alpha with no multi-file support.
3. *Unknown*: Exact findings count and categorization of the parallel in-flight
   25.72a slice running on another branch; this survey provides independent
   cross-check numbers (853 total findings).
