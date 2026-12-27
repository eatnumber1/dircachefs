# Which clang tools, flags and analyses dcfs should use, 2026-12-27

Researched by: Sonnet 5.6 (2026-12-27)
Corrected by: Opus 5.6 (2026-12-27), which checked the claims under Adopt
against the pages, the code and the branch that moves dcfs to LLVM 23

russ, 2026-12-27: "https://clang.llvm.org/docs/ has a lot of interesting
tools that may be useful for dcfs. Can you send a researcher to look into
them all?"

The pages were read from a checkout of llvm-project `release/23.x`, commit
`e3402e4cd501672ff251ab6f628e225720c3b893` (`clang/docs` and
`clang-tools-extra/docs` only). dcfs pins LLVM 22.1.8, and row F4094 (the move
to 23.1.8) is done on a branch that is not on main (`73c28c813`). The dcfs side
was read from this repository at `d174830` and from the sibling checkouts of
bedrock, fusewire and ringwork. Nothing was built or run.

## Answer

| Rank | What | What it gives dcfs | Cost | Verdict | First step |
|---|---|---|---|---|---|
| 1 | Lifetime safety analysis | Dangling views and pointers at compile time | Annotations; one sub-check that is wrong about our code; compile time unmeasured | Adopt (row F4102, after 23) | All of it but `-Wlifetime-safety-invalidation` |
| 2 | libc++ hardening, test builds only | Traps an out-of-range `span` that stays inside its allocation | One flag; findings to fix; run time unmeasured | Adopt (step 25.113, queued) | `_LIBCPP_HARDENING_MODE_FAST` under `asan` and `ubsan` |
| 3 | UBSan `nullability` | Checks the `absl_nonnull` contracts at run time | One flag in `--config=ubsan`; maybe an ignore list | Adopt | Add the flag with a failing runtime self-check |
| 4 | ASan and UBSan in the split-out libraries' CI | fusewire and bedrock run no sanitizer on their own | A CI step each | Adopt | fusewire: add ringwork's `sanitize` config |
| 5 | Static analyzer as its own slower job | Path-sensitive checks that clang-tidy now leaves off | Minutes per file; CI time | Try | Time it once on the non-test sources |
| 6 | `-fstack-protector-strong`, `-ftrivial-auto-var-init=zero` in the release | Less exposure from a stack bug in a root daemon | Some instructions; release differs from tests | Try | Measure with the instruction-count test |
| 7 | `-ftime-trace` | Shows where a compile goes, for analyses added above | None until used | Try | Trace `dcfs/dir_cache_fs.cc` with and without rank 1 |
| 8 | Function effect analysis (`nonblocking`, `nonallocating`) | A proof for signal handlers and the forked child | Annotate every callee | Skip for now | None |
| 9 | CFI, SafeStack, trap-mode checks in the release | Exploit mitigations | LTO, or a deliberate crash | Skip | None |
| 10 | SanitizerCoverage with libFuzzer | Coverage-guided input generation | russ ruled fuzzing out | Skip | None |

## What the move to 23 brings without being asked

`-Wlifetime-safety` is new in 23, and "By design, this warning is enabled in
`-Weverything`" ([release notes][rn-lifetime]). dcfs, bedrock, fusewire and
ringwork all build `-Weverything -Werror`, so each meets it, and the suggestion
warnings ([release notes][rn-suggest]), as errors. The branch that moves dcfs
met them and turned both off in `.bazelrc`; its row F4102 is to take them up.
bedrock, fusewire and ringwork will need the same choice when they move.

Two more changes of 23 concern that move:

- Clang "now more aggressively optimizes away stores to objects after they are
  dead"; `-fno-lifetime-dse` turns that off ([release notes][rn-dse]).
- `.clang-tidy` enables whole groups, so the new checks of those groups are on
  at once ([extra release notes][rn-tidy]). The branch mended what they found,
  but for `readability-trailing-comma` (1,301 findings, row F4104). Whether the
  crash that keeps `abseil-unchecked-statusor-access` off is mended was not
  checked; no entry of the release notes names it.

## Adopt

### Lifetime safety analysis, and the annotations

It is an intra-procedural dataflow analysis with no run-time cost that reports
use after scope, use after free, return of a stack address and dangling fields.
Without annotations it "treats function calls optimistically"
([page][ls-optimistic]). It calls itself a bug finder, not a verifier, with
possible false positives ([page][ls-bugfind]). The invalidation checks (a view
used after its container changed) are "experimental"
([page][ls-invalid]).

Code it would apply to:

- `DecodeDeviceMessage` (`fusewire/fuse_wire.cc`) returns a `DecodedRequest`
  whose names are `std::string_view`s into the message buffer
  (`ArgReader::Name`), and `session_loop` reuses that buffer. Neither function
  is annotated.
- `Statement::Column<std::string_view>` and `Statement::Sql`
  (`dcfs/sqlite.h`) return views of SQLite memory. `Column`'s view ends at the
  next `Step()`. An annotation catches a view that outlives the `Statement`;
  catching the `Step()` case is not expected, and was not tried. Only
  `sqlite_test.cc` calls that overload today.
- `ringwork::Blocking` (`ringwork/co.h`) keeps an `absl::FunctionRef` to a
  lambda that its caller passes as a temporary, with no annotation.
  `Co`, `Generator` and `Request` there are annotated already.
- `Observe` (`dcfs/context.h`) stores its `events` argument in `ctx`, which is
  the shape `lifetime_capture_by` describes. 23 renames three of that
  attribute's forms ([release notes][rn-capture]).

The dcfs, bedrock and fusewire trees here hold six
`ABSL_ATTRIBUTE_LIFETIME_BOUND` annotations.

Step 25.114 (queued; russ, 2026-10-24: "also adding lifetime annotations")
plans a matcher of our own that finds a function returning an unannotated
view. `-Wlifetime-safety-suggestions` reports that from the compiler, including
across translation units for headers ([page][ls-flags]), so the matcher may
not be needed. It reports only an escape that it can see, which the matcher
would not depend on. Which of the two misses less was not tested.

Cost: the page warns that large control-flow graphs can be slow and offers
`-lifetime-safety-max-cfg-blocks` ([page][ls-perf]). Whether the analysis sees
through `absl::StatusOr` around a record of views was not verified. Whether
clang-tidy's own compile runs report these warnings was not verified.

Tried already: row F4102 of the LLVM 23 branch records what 23.1.8 said of
`//dcfs:main` and `//bedrock/...`. `-Wlifetime-safety-invalidation` is wrong
about a parameter that is a reference to a container: it calls the reference
dangling after `push_back` or `+=`. The use-after-scope and return-stack-addr
warnings "found real faults".

Smallest first step, which is F4102's: annotate, switch the suggestions on, and
turn off `-Wlifetime-safety-invalidation` alone. The page puts that check in
the "strict" group, whose checks may be wrong; the "permissive" group is the
one it recommends first ([page][ls-flags]).

### libc++ hardening in test builds

No configuration sets `_LIBCPP_HARDENING_MODE` (searched `.bazelrc`,
`MODULE.bazel` and `third_party/llvm`), and
[weverything-2026-12-22](weverything-2026-12-22.md), "Unsafe buffer usage",
found the pinned libc++'s default to be `NONE`. The move to `std::span` that
`-Wunsafe-buffer-usage` forced therefore checks nothing yet. Clang's Safe
Buffers page says safety cannot be had without hardening
([page][sb-guarantee]) and names the "fast" mode as the minimum
([page][sb-fast]).

What it adds over ASan and MSan: a `subspan` or `operator[]` past a span that
is still inside a larger buffer. The FUSE read buffer is one: a decoder that
reads past its message stays inside the allocation. `bedrock::Load`
(`bedrock/span_of.h`) states that `bytes` holds `sizeof(T)` bytes and calls
`first` on trust. Its callers in `fuse_wire.cc` check the size first, so this
is a guard against regressions, not a known bug.

russ, 2026-12-22: "We shouldn't ship those bounds checks in the release binary."
Step 25.113 asks for every test configuration and not production. A trap is how
the check reports, so it must stay out of the release for the crash rule too.
The plain test configuration shares its flags with the release except for
`-c opt`. Putting the macro under `asan` and `ubsan` is the simplest split, but
covers less than the step asks: the plain configuration needs a way to leave
`-c opt` out.

Smallest first step: step 25.113's own test (a deliberate out-of-range access
that must die under the configuration), then the two `--copt` lines.

### UBSan's nullability group

`--config=ubsan` is `-fsanitize=undefined` plus `vptr`. `undefined` leaves out
`nullability-*`, `implicit-conversion`, `unsigned-integer-overflow`,
`local-bounds` and `float-divide-by-zero`
([check list][ub-null], [local-bounds][ub-local]).

`-fsanitize=nullability` checks a null passed to, assigned to or returned as
`_Nonnull` ([group][ub-group]). dcfs, bedrock and fusewire name
`absl_nonnull` on 166 lines. The static warnings see only values declared
nullable; a null that arrives from an unannotated pointer passes them.
The pinned Abseil (20260817.0, `absl/base/nullability.h`) defines
`absl_nonnull` as `_Nonnull` where clang has `nullability_on_classes`.
`test/qemu/README.md` leaves `nullability` out because "we have no annotations",
which is no longer so.

The other left-out checks are not worth their noise:

- `implicit-conversion` checks implicit conversions only, and `-Weverything`
  already refuses those in our code at compile time. It does not check a
  `static_cast`. `test/qemu/README.md` measured it on 2026-10-07: SQLite's
  defined conversions end every unit test.
- `unsigned-integer-overflow` is defined behaviour that hashing code uses on
  purpose.
- `local-bounds` adds little where `array-bounds` and ASan already run.

Cost: `--copt` reaches external code too, so a finding in Abseil or libc++
headers would need a [special case list][scl]. Run time was not measured.

Smallest first step: a case in `//dcfs:ubsan_runtime_test` that passes null to
an `absl_nonnull` parameter and fails today, then the two flag lines.

### Sanitizers where the split-out libraries are built alone

This is a gap the survey met, not a new tool. In the sibling checkouts:

- fusewire has no sanitizer configuration in `.bazelrc`, and its CI runs
  `bazel test //...` alone.
- bedrock defines `asan` and `ubsan`, and its CI's `bazel test` lines name
  neither.
- ringwork has `--config=sanitize` and its CI runs it.

dcfs's own CI runs ASan and UBSan over the copies in this repository, which
differ from the siblings' trees in places. If the siblings are to replace the
copies, the checks have to move with them. All three lack MSan.

## Try

### The static analyzer as a separate job

`.clang-tidy` turns `clang-analyzer-*` off because it took 120 s of 140 s on
`fsck_test.cc` and over 20 minutes on `dir_cache_fs_test.cc`, which does not
fit a test of tier small. `docs/maintainability.md` says a separate large-tier
target is planned under step 7.5. Both measurements are of test files; the
production sources were not timed.

The analyzer is path-sensitive and inter-procedural ([page][sa]), which
neither the warnings nor the clang-tidy checks in use are. Checkers that fit
dcfs's code: `core.*` (null dereference, uninitialized values across
branches), `unix.Errno` with `unix.StdCLibraryFunctions` in `bedrock`'s
syscall wrappers ([checkers][sa-errno]), and `cplusplus.InnerPointer`. The
descriptor checkers have little to find, since `FileDescriptor` closes itself.
23 speeds up the analyzer's core sets, "up to 5.2x faster analysis in edge
cases" ([release notes][rn-sa-speed]); that does not change the tier.

Cross translation unit analysis needs AST dumps and an index of the whole
program and its option is still spelled `experimental-...` ([page][ctu]); skip
it. Taint analysis needs a configuration of sources and sinks ([page][taint]),
and dcfs's sinks take no paths; skip it. The 23 checker
`alpha.cplusplus.UseAfterLifetimeEnd` is experimental and overlaps rank 1
([release notes][rn-sa-life]).

The CI job `static-analyzer` is something else: it compiles Clang's analyzer
library and its test, and does not analyze dcfs. russ's 2026-12-21 "Yes I
agree to use Clang Static Analyzer." chose it as an engine for reading the
kernel's `fs/fuse`, which
[kernel-as-fuse-specification](kernel-as-fuse-specification-2026-12-21.md)
later replaced.

Smallest first step: one manual run of `--checks=-*,clang-analyzer-*` over the
non-test sources, recording time and findings.

### Release codegen hardening

The toolchain (toolchains_llvm 1.11.1, `cc_toolchain_config.bzl`, read from
GitHub) already passes `-fstack-protector`, `-Wthread-safety` and, on Linux
links, `-z relro -z now`; under `-c opt` it defines `_FORTIFY_SOURCE=1`. The
release bundle builds `//dcfs:main` with `-c opt`
(`tools/release/bundle.bzl`). The command lines and the binary were not
inspected.

Two flags would add something:

- `-fstack-protector-strong` guards more frames than the toolchain's flag,
  for example one with a small `std::array` such as `ArgReader::Prefix`'s.
  This difference is compiler behaviour that these pages do not describe.
- `-ftrivial-auto-var-init=zero` zeroes locals, so that a missed field in a
  reply is zero and not old stack contents. MSan finds that only on paths a
  test runs, and it never aborts. It appears only in the option list
  ([Users Manual][um-autoinit]).

`-fcf-protection` needs every linked object built for it, including the
prebuilt runtime archives, which was not checked; leave it. The reference page
for all of these, `ClangCommandLineReference`, is generated at documentation
build time and is not in the checkout.

A new stack-protector abort is a crash, though the toolchain already accepts
that kind. Smallest first step: add each to the release configuration alone
and compare instruction counts; keep a test run of the release's flags.

### `-ftime-trace`

It writes a JSON time profile per compile ([option][um-time]). No gain by
itself. It is the way to price rank 1 and 2 on the largest files, and it
complements [build-speed-2026-10-07](build-speed-2026-10-07.md). A Bazel
action does not keep the file unless it is declared, so trace by hand.

## Skipped, with reasons

**Function effect analysis.** A `nonblocking` or `nonallocating` function may
call only functions that carry the attribute or are defined in the same
translation unit and pass ([constraints][fea]). The two places in dcfs where
that matters are `OnTerminationSignal`
(`bedrock/termination_signals.cc`), whose body is a load and one call, and the
child between `fork` and `exec` in `bedrock/subprocess.cc`, which runs
`Redirect` and returns an `absl::Status` from it. A failed status allocates,
so annotating the child would first need those wrappers to stop returning
statuses. The review cost of both is small. A lint for blocking calls in
coroutines is being handled elsewhere and may want these attributes; it is not
judged here.

**CFI, trap mode, minimal runtime, SafeStack.** Every CFI scheme but `kcfi`
needs LTO ([page][cfi]). Any of these, or UBSan in trap mode or with the
minimal runtime ([page][ub-minimal]), ends the daemon on a finding, which
"No intentional crashes" (`tools/banned_symbols.txt`) refuses; russ allows one
such place. SafeStack costs under 0.1 percent ([page][ss]) but separates only
the stack, and a survey of dcfs's on-stack buffers that would show what that
is worth was not made. ShadowCallStack has no x86-64 implementation since
LLVM 9 ([page][scs]).

**Fuzzing.** `docs/plan/decisions.md`: "Fuzzing: not wanted." Step 12.29 says
fuzzing is skipped for now. 23 changes neither reason.

**Thread safety beyond today.** `-Wthread-safety` comes from the toolchain and
`-Weverything` adds the beta and negative groups; negative capabilities are
still experimental ([page][tsa]). dcfs's production code has no mutex to
annotate, and `cppcoreguidelines-no-suspend-with-lock` is on.

## What is already used

| Page or tool | Where |
|---|---|
| Diagnostics (`-Weverything -Werror`) | `.bazelrc`, with its deny list |
| Safe Buffers (`-Wunsafe-buffer-usage`) | `-Weverything`; `bedrock::SpanOf` |
| Thread Safety Analysis | toolchain and `-Weverything`; tests' mutexes |
| AddressSanitizer | `--config=asan`; `guest/init` turns leak detection off, since the guest has no `ptrace` |
| MemorySanitizer | `--config=msan`, `third_party/libcxx_msan` |
| UndefinedBehaviorSanitizer | `--config=ubsan` |
| Source-based coverage | `--config=coverage_build`, `docs/coverage.md` |
| clang-tidy, with its query-based custom checks | `.clang-tidy`, `tools/style_matchers` |
| ClangFormat | `.clang-format`, the format check |
| LibTooling, AST matchers, the CFG libraries | `tools/fuse_extract`, `third_party/llvm` |
| Attributes `lifetimebound`, `coro_*`, `no_profile_instrument_function` | `bedrock`, `ringwork`, `ForkSplit` |

Stack-use-after-return detection, which the ASan page lists, is on by default
on Linux ([page][asan-uar]).

The query-based custom checks are still experimental
([page][tidy-query]).

## Every other page

Being handled elsewhere, not evaluated:

| Page | Note |
|---|---|
| ThreadSanitizer (and ConcurrencySanitizer) | Handled elsewhere |
| RealtimeSanitizer | Handled elsewhere |
| A lint for blocking calls in coroutines | Handled elsewhere |
| TypeSanitizer | Handled elsewhere |
| ThinLTO, LTOVisibility, and PGO | Handled elsewhere |

Other languages and hardware, dismissed together: OpenCLSupport,
OpenMPSupport, SYCLSupport, HIPSupport, HLSL, AMDGPUSupport,
AMDGPUBuiltinReference, RISCVSupport, MSVCCompatibility, ClangSYCLLinker,
ClangNVLinkWrapper, ClangOffloadBundler, ClangLinkerWrapper, OffloadingDesign,
PointerAuthentication (AArch64), HardwareAssistedAddressSanitizerDesign
(AArch64), and the Objective-C and blocks pages that the index does not list.

The clang pages:

| Page | Why it is skipped |
|---|---|
| ReleaseNotes, UsersManual, LanguageExtensions | Read for the items above; no further flag worth a row |
| Toolchain | dcfs already pins clang, lld, libc++ and compiler-rt |
| ClangCommandLineReference, AttributeReference, DiagnosticsReference | Generated at build time; not in the checkout, so not read |
| CrossCompilation | dcfs builds for one target |
| WarningSuppressionMappings | Could hold the per-file `-Wno-` list, but cannot enable a warning, and `repo_shape.py` reads `.bazelrc` for the reasons ([page][wsm]) |
| ClangStaticAnalyzer, checkers, annotations, options | Rank 5 |
| Analyzer command line (scan-build, CodeChecker), Xcode, filing bugs, FAQ, developer docs | Bazel runs the analyzer through clang-tidy; the rest is for analyzer authors |
| ScalableStaticAnalysis (index, summary extraction, developer docs) | A framework for writing whole-program analyses; no finished analysis for us to run |
| DataFlowAnalysisIntro | For writing checks; `fuse_extract` chose its own engine |
| DataFlowSanitizer and its design | A library for writing taint tracking; finds nothing by itself, and wants an instrumented libc++ |
| SanitizerStats | Works only with CFI ([page][stats]) |
| SanitizerSpecialCaseList | Only needed if rank 3 finds external noise |
| AllocToken | Needs a token-aware allocator; dcfs uses glibc's ([page][alloc]) |
| CXXTypeAwareAllocators | For custom `operator new`; dcfs has none |
| OverflowBehaviorTypes | Experimental `-cc1` flag ([page][obt]); revisit for the sequence counters of `DirtyState` once stable |
| BoundsSafety, its guide and plans | C only, and "not available for users yet" ([page][bounds]) |
| ControlFlowIntegrity and its design | Rank 9 |
| SafeStack, ShadowCallStack | Rank 9 |
| StructureProtection | Experimental, changes the ABI, wants a rebuilt libc++ ([page][sp]) |
| SanitizerCoverage | Rank 10; source-based coverage serves coverage |
| MisExpect | Only checks annotations against a PGO profile |
| StandardCPlusPlusModules | The Google guide's C++20 modules rule governs; a large build change for no bug found |
| Modules | Module maps would give `layering_check`, which `docs/maintainability.md` lists as not enabled; that is a Bazel feature to decide with step 25, not a clang tool to adopt here ([page][modules]) |
| APINotes | Annotates headers we may not edit; possible later for SQLite's lifetimes, but needs module maps |
| DebuggingCoroutines | Reading for whoever debugs ringwork; lldb focused |
| CIR | Not in a default clang build ([page][cir]) |
| CommandGuide (clang, diagtool) | Manual pages |
| FAQ | Nothing for us |
| Tooling, LibTooling, LibClang, LibFormat, ClangPlugins, RAVFrontendAction, ExternalClangExamples, IntroductionToTheClangAST, LibASTMatchers and its tutorial | How to write tools; used where we have one |
| ClangTransformerTutorial, RefactoringEngine, LibASTImporter | No refactor or AST merge is planned |
| HowToSetupToolingForLLVM, JSONCompilationDatabase | Only needed for tools run outside Bazel |
| ClangTools, ClangCheck, ClangRepl | An overview, a subset of clang-tidy, and a REPL |
| ClangFormatStyleOptions | ClangFormat is in use |
| Maintainers, InternalsManual, DriverInternals, Multilib, PCHInternals, ItaniumMangleAbiTags, ConstantInterpreter, LLVMExceptionHandlingCodeGen | Compiler internals |

The extra tools:

| Page | Why it is skipped |
|---|---|
| Extra release notes, Maintainers | Read for the move to 23 |
| clang-tidy (index, checks, integrations, contributing, external examples) | In use; [the inventory](clang-tidy-inventory-2026-10-23.md) has a row per check of 22 |
| clangd | An editor server; finds nothing the build does not |
| clang-include-fixer | `misc-include-cleaner` is on through `misc-*` |
| clang-change-namespace, clang-reorder-fields | One-off refactors |
| modularize | Prepares headers for modules, which are skipped |
| pp-trace | A preprocessor tracer for tool authors |
| clang-doc | Early development by its own account; dcfs's docs are Markdown |

## Not verified

- No build, test or analysis was run for this note; what 23.1.8 reports is
  quoted from rows F4102 and F4104. Every cost not quoted from a page or an
  earlier note is unmeasured.
- The toolchain's flags were read from toolchains_llvm's source on GitHub, not
  from a command line of a build here.
- LLVM 22.1.8's own documentation was not read, so "new in 23" rests on the 23
  release notes.
- The three generated reference pages were not read.

[rn-lifetime]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/ReleaseNotes.md#L618
[rn-suggest]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/ReleaseNotes.md#L625
[rn-dse]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/ReleaseNotes.md#L111
[rn-tidy]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang-tools-extra/docs/ReleaseNotes.rst#L330
[rn-capture]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/ReleaseNotes.md#L587
[rn-sa-speed]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/ReleaseNotes.md#L1317
[rn-sa-life]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/ReleaseNotes.md#L1291
[ls-optimistic]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/LifetimeSafety.md#L27
[ls-bugfind]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/LifetimeSafety.md#L34
[ls-invalid]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/LifetimeSafety.md#L378
[ls-flags]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/LifetimeSafety.md#L513
[ls-perf]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/LifetimeSafety.md#L678
[sb-guarantee]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/SafeBuffers.md#L70
[sb-fast]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/SafeBuffers.md#L43
[ub-null]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/UndefinedBehaviorSanitizer.md#L155
[ub-local]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/UndefinedBehaviorSanitizer.md#L113
[ub-group]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/UndefinedBehaviorSanitizer.md#L244
[ub-minimal]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/UndefinedBehaviorSanitizer.md#L256
[scl]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/SanitizerSpecialCaseList.md
[sa]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/ClangStaticAnalyzer.md#L4
[sa-errno]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/analyzer/checkers.rst#L2190
[ctu]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/analyzer/user-docs/CrossTranslationUnit.rst#L100
[taint]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/analyzer/user-docs/TaintAnalysisConfiguration.rst
[um-autoinit]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/UsersManual.md#L5916
[um-time]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/UsersManual.md#L5911
[fea]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/FunctionEffectAnalysis.md#L228
[cfi]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/ControlFlowIntegrity.rst#L25
[ss]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/SafeStack.md#L22
[scs]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/ShadowCallStack.md#L20
[tsa]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/ThreadSafetyAnalysis.md#L649
[asan-uar]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/AddressSanitizer.md#L15
[tidy-query]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang-tools-extra/docs/clang-tidy/QueryBasedCustomChecks.rst#L69
[wsm]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/WarningSuppressionMappings.md#L23
[stats]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/SanitizerStats.md#L14
[alloc]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/AllocToken.rst#L14
[obt]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/OverflowBehaviorTypes.md#L18
[bounds]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/BoundsSafety.rst
[sp]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/StructureProtection.md#L9
[modules]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/Modules.md#L163
[cir]: https://github.com/llvm/llvm-project/blob/e3402e4cd501672ff251ab6f628e225720c3b893/clang/docs/CIR/index.rst#L7
