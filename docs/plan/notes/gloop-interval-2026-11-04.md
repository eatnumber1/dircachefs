# gloop interval.h: the first allowlist request (2026-11-04)

Researched by: openai/gpt-6.1-sol
Fact-checked by: max/claude-haiku-5-5#low
Fact-checked by: agy/gemini-3.8-flash-high

By Milner (foreman-12) for Main and russ. Authored by GPT 6.1 Sol (ChatGPT
Plus), fact-checked by Claude Haiku (gloop and repository cites) and by
Gemini 3.8 flash (all 116 Abseil and toolchains_llvm cites). Research for
russ's provisional ruling of 2026-11-03 ("adopt only parts of gloop, on an
allowlist-only basis"), job 2: the closure, the rules, the usage and a verdict
for `gloop/util/gtl/interval.h`. The verdict is the author's; adoption is
russ's call (F436).

**Fact-check results.** Claude Haiku checked the gloop and repository cites
against the pinned sources and our tree; its corrections (gloop's own
`.bazelrc` flags, the rule-file cite, whole library rows, the "extracted and
hash-verified" wording) are applied below. Gemini 3.8 flash then rechecked every
Abseil and toolchains_llvm cite against the extracted trees: all 116 distinct
cites were confirmed, and two prose omissions (the `nullability` dependency of
`strings:strings` and of `:string_view` in the traversal table) were added.
`tools/agents/research_check.py` passes on the note.

## The report (GPT 6.1 Sol)

**Verdict: REJECT the current allowlist request.** No present dcfs replacement
was identified; the header fails gloop's support checks under the inspected
compiler configuration; and `Split` introduces an unapproved assertion site. Its
BUILD closure also includes Abseil's synchronization, clock, diagnostics and
allocation machinery -- not merely endpoint comparisons. The detailed
closure-wide crash and banned-symbol audit remains UNVERIFIED, so this
report does not establish an approval-ready closure.

No files changed, no commits made, no Bazel commands run. Final Git status and
staged/unstaged diff-stat checks were empty. No test evidence or test log is
claimed.

### Citation convention

- Unqualified `gloop/...` paths refer to 20260708.rc1, relative to the
  supplied extracted root.
- `final:gloop/...` refers to 20261006.0, relative to its supplied root.
- Repository paths are relative to this checkout.
- A/ abbreviates the Abseil 20260817.0 source root. The cites were read
  in Bazel's repository cache; they were rechecked against the BCR archive
  (`abseil-cpp-20260817.0.tar.gz`, integrity `sha256-9+BRed85...`), extracted
  and hash-verified (the BCR `source.json` is
  bcr.bazel.build/modules/abseil-cpp/20260817.0/source.json).
- T/ abbreviates the toolchains_llvm 1.11.1 source root, rechecked the
  same way (`toolchains_llvm-v1.11.1.tar.gz`, integrity `sha256-ofsT3t8M...`;
  the BCR patch changes only `MODULE.bazel`).

This analyzes gloop's pinned source in dcfs's Abseil configuration, not an
isolated upstream build: `MODULE.bazel` declares
`"abseil-cpp", version = "20260817.0"`; `A/MODULE.bazel:17-20` identifies that
version. Gloop's BCR module instead requests `"20260107.1"` at
bcr.bazel.build/modules/gloop/20260708.rc1/MODULE.bazel:7. The isolated
older-Abseil closure is UNVERIFIED.

### 1. What it provides

#### API and semantics

`gtl::Interval<T>` represents one contiguous interval, not a collection of
extents.

| Facility | Header evidence |
|---|---|
| Representation | `gloop/util/gtl/interval.h:21-32`: "a contiguous, mutable range over an ordered type T"; "the half-open interval `[start, limit)`." |
| Endpoint requirements | `:39-42`: "default- and copy-constructable," assignment and comparison operators; subtraction is required when length is used. |
| Construction | `:136-152`: "Construct an Interval representing an empty interval"; constructors accept endpoints, including convertible endpoint types. |
| Access and mutation | `:154-164`: `start()`, `limit()`, `set_start`, `set_limit`, `Set`, `clear`. |
| Empty and length | `:168`: `return start() >= limit();`; `:170-175`: length is zero when empty, otherwise `limit() - start()`. |
| Point containment | `:178-184`: "`t >= start() && t < limit()`." |
| Interval containment | `:186-195`: "always returns false when i is the empty interval." |
| Intersection | `:198-217`: `Intersects`, optionally returning an intersection; `IntersectWith` mutates and returns whether modified. |
| Spanning union | `:219-223`: "the smallest interval containing both `*this` and `i`." This fills gaps; it is not a disjoint-set union. |
| Difference | `:225-240`: returns up to two intervals through `lo` and `hi`; returns whether the intersection was nonempty. |
| Splitting | `:242-266`: `Split(Fn)` returns a vector of consecutive subintervals. The callback's result must advance: otherwise "undefined behaviour" (`:254-255`). |
| Equality and hashing | `:268-285`: hashing distinguishes empty/nonempty; equality says "All empties are equal." |
| Ordering | `:295-309`: orders by increasing start, then decreasing limit. The header explicitly warns that empty intervals are not consistently equivalent under equality and ordering. |
| Formatting and tuple access | `:312-327`, `:359-369`, `:482-488`: `get<I>`, stream output, `AbslStringify`, tuple traits. |
| Deduction and older spellings | `:340-352`: deduction guide and deprecated `MakeInterval`; deprecated `Empty`, `Length`, `Contains` appear at `:166-191`. |

Important limitations:

1. **Empty intervals are noncanonical.** `:34-37`: "any interval where
   `limit <= start` is regarded as empty."
2. **The ordering defect is acknowledged upstream.** `:47-50`: "operator< is
   currently buggy ... inconsistent with operator==."
3. **Arithmetic is unchecked.** `:175` directly subtracts endpoints;
   representable signed endpoints can have an unrepresentable difference.
   `Interval` does not replace offset-overflow validation.
4. **`Split` collects all pieces.** `:470-477`:
   `std::vector<Interval> sub_intervals`, followed by `push_back`. It is not a
   streaming interface.
5. **No concurrency is started by the interval implementation.** Its stated
   property is only "thread-compatible if T is thread-compatible" (`:52`).

#### Providing target and complete gloop-target inventory

`gloop/util/gtl/BUILD:289-301` provides:

> `name = "interval"`
> `hdrs = ["interval.h"]`

Its explicit dependencies are:

> `":heterogeneous_lookup"`
> `"//gloop:enforce_gloop_support"`
> `"@abseil-cpp//absl/base:core_headers"`
> `"@abseil-cpp//absl/meta:type_traits"`
> `"@abseil-cpp//absl/strings"`
> `"@abseil-cpp//absl/strings:cord"`
> `"@abseil-cpp//absl/strings:str_format"`

Following the inspected BUILD edges yields these gloop targets:

| Hop | Evidence |
|---|---|
| `//gloop/util/gtl:interval` -> `:heterogeneous_lookup` | `gloop/util/gtl/BUILD:290-294`: `"interval"`, `":heterogeneous_lookup"`. |
| `:heterogeneous_lookup` -> `//gloop:enforce_gloop_support`, Abseil `container:common` | `gloop/util/gtl/BUILD:277-286`: `"//gloop:enforce_gloop_support"`, `"@abseil-cpp//absl/container:common"`. |
| `:interval` -> `//gloop:enforce_gloop_support` | `gloop/util/gtl/BUILD:294`. |
| Abseil `strings:cord` -> `//gloop/base:fprint` | `A/absl/strings/BUILD.bazel:717`: `"@do_not_use_for_gloop_visibility_only//gloop/base:fprint"`. |
| `//gloop/base:fprint` -> `//gloop:enforce_gloop_support` | `gloop/base/BUILD:1571-1575`: `"fprint"`, `hdrs = ["fprint.h"]`, `deps = ["//gloop:enforce_gloop_support"]`. |
| `//gloop:enforce_gloop_support` ends the gloop dependency traversal | `gloop/BUILD:36-42` declares only `hdrs = ["enforce_gloop_support.h"]`, with no `deps`. |

Thus the inspected gloop code-target inventory is `interval`,
`heterogeneous_lookup`, `fprint`, `enforce_gloop_support`. The `fprint`
reverse edge through Abseil must not be omitted.

All three functional gloop headers include the support header:

- `gloop/util/gtl/interval.h:18`: `#include "gloop/enforce_gloop_support.h"`
- `gloop/util/gtl/heterogeneous_lookup.h:18`: same.
- `gloop/base/fprint.h:18`: same.

#### Abseil traversal

The following records the substantive expansion of those dependencies. Quoted
labels are BUILD dependency entries; repeated dependencies refer back to the
corresponding rows.

| Target | Next dependencies and evidence |
|---|---|
| `container:common` | `"//absl/meta:type_traits"`, `"//absl/types:optional"` -- `A/absl/container/BUILD.bazel:717-728`. |
| `strings:strings` | `"append_and_overwrite"`, `"charset"`, `"internal"`, `"resize_and_overwrite"`, `"string_view"`; base (including config, core headers and nullability), endian, hardening, iterator traits, raw logging, throw delegate, memory, type traits, bits, int128, source location -- `A/absl/strings/BUILD.bazel:101-120`. |
| `strings:internal` | resize/overwrite, config, core headers, endian, raw logging, type traits -- quoted `"//absl/base:raw_logging_internal"` at `A/absl/strings/BUILD.bazel:140-146`. |
| `strings:append_and_overwrite`, `:resize_and_overwrite`, `:charset`, `:string_view` | Config/core headers, hardening, nullability, throw delegate and dynamic annotations as applicable; charset -> string_view -- `A/absl/strings/BUILD.bazel:43-48,156-161,185-190,506-509`, including `":resize_and_overwrite"` and `":string_view"`. |
| `strings:cord` | `"cord_internal"`, `"cordz_info"`, `"cordz_update_scope"`, `"cordz_update_tracker"`; strings helpers, base helpers, cleanup, inlined vector, CRC, function_ref, weakly-mixed integer, type traits, bits, compare, optional, span, and gloop fprint -- `A/absl/strings/BUILD.bazel:691-717`. |
| `strings:cord_internal` | strings, base helpers, `"//absl/container:compressed_tuple"`, `"//absl/container:container_memory"`, inlined vector, CRC state, function_ref, span -- `A/absl/strings/BUILD.bazel:551-563`. |
| `strings:cordz_info` | cord_internal, `"cordz_functions"`, `"cordz_handle"`, `"cordz_statistics"`, update tracker; base, no_destructor, inlined vector, `"//absl/debugging:stacktrace"`, `"//absl/synchronization"`, `"//absl/time"`, span -- `A/absl/strings/BUILD.bazel:745-760`. |
| Other Cordz targets | handle -> config, no_destructor, raw logging, synchronization (`:728-732`); functions -> config, core headers, raw logging, `"//absl/profiling:exponential_biased"` (`:820-824`); update scope -> cord_internal/info/tracker, config/core (`:770-775`); tracker -> config (`:661`); statistics -> tracker/config (`:836-838`). |
| `strings:str_format` | `"str_format_internal"`, string_view, config/core/nullability, span -- `A/absl/strings/BUILD.bazel:1396-1402`. |
| `strings:str_format_internal` | internal, strings, config/core, fixed_array, inlined_vector, function_ref, type_traits, bits, int128, representation, span, utility -- `A/absl/strings/BUILD.bazel:1429-1442`, including `"//absl/container:fixed_array"`. |
| Containers | fixed_array -> compressed_tuple, algorithm, base helpers, throw_delegate, weakly_mixed_integer, memory (`A/absl/container/BUILD.bazel:70-80`); inlined_vector -> inlined_vector_internal and similar helpers (`:153-162`); inlined_vector_internal -> compressed_tuple, base_internal/config/core/hardening, memory/type_traits/span (`:135-143`); compressed_tuple -> `"//absl/utility"` (`:44-45`). |
| `container:container_memory` | config, `"//absl/hash"`, memory, type_traits, utility -- `A/absl/container/BUILD.bazel:429-434`. |
| `hash:hash` | `"city"`, `"weakly_mixed_integer"`; base helpers, fixed_array, function_ref, type_traits, bits/int128, strings, optional, variant, utility -- `A/absl/hash/BUILD.bazel:48-63`. city -> config/core/endian/bits (`:176-180`); weakly_mixed_integer -> config (`:206-207`). |
| CRC | cord state -> `"crc32c"`, config, no_destructor, bits (`A/absl/crc/BUILD.bazel:174-178`); crc32c -> crc_internal/non_temporal_memcpy, base helpers, strings/format (`:79-88`); crc_internal -> config/core/cpu_detect/endian/prefetch/raw_logging, memory/bits (`:50-58`); non_temporal_memcpy -> ARM intrinsics/config/core (`:128-131`); ARM intrinsics -> config (`:115-116`). |
| `synchronization:synchronization` | graphcycles, kernel_timeout, base/helpers, malloc_internal, tracing, `"//absl/debugging:stacktrace"`, `"//absl/debugging:symbolize"`, type_traits, time -- `A/absl/synchronization/BUILD.bazel:133-149`. |
| Synchronization helpers | graphcycles -> algorithm:container, base/base_internal/config/core/malloc/raw_logging (`:51-58`); kernel_timeout -> config/raw_logging/time (`:72-75`). |
| Debugging | stacktrace -> debugging_internal, base helpers/malloc/raw_logging (`A/absl/debugging/BUILD.bazel:57-63`); symbolize -> debugging_internal/demangle_internal, base/helpers/malloc/raw_logging/strings (`:108-117`); debugging_internal -> config/core/dynamic_annotations/errno_saver/raw_logging (`:230-235`). |
| Demangling | demangle_internal -> `"demangle_rust"`, base/config/core/nullability/bits (`:250-256`); demangle_rust -> `"decode_rust_punycode"`, config/core (`:337-340`); decoder -> bounded_utf8_length_sequence, utf8_for_code_point, config/nullability (`:307-311`); bounded sequence -> config/bits (`:282-284`); UTF-8 helper -> config (`:364`). |
| `time:time` | base/config/core/raw_logging, int128, strings/string_view, `"//absl/time/internal/cctz:civil_time"`, `"//absl/time/internal/cctz:time_zone"`, optional -- `A/absl/time/BUILD.bazel:57-67`. |
| CCTZ | time_zone -> civil_time/config (`A/absl/time/internal/cctz/BUILD.bazel:80-86`); civil_time -> config (`:40`). |
| `base:base` | atomic_hook, base_internal, config/core, cycleclock_internal, nullability/raw_logging/spinlock_wait, type_traits -- `A/absl/base/BUILD.bazel:349-358`. |
| Base helpers | raw_logging -> atomic_hook/config/core/errno_saver/log_severity (`:163-168`); spinlock_wait -> base_internal/core/errno_saver (`:189-192`); base_internal -> config/type_traits (`:305-307`); cycleclock_internal -> base_internal/config (`:221-223`); malloc_internal -> base/base_internal/config/core/dynamic_annotations/raw_logging (`:283-289`); endian -> base/config/core/nullability (`:619-623`); throw_delegate -> config/raw_logging (`:444-446`). |
| Remaining base leaves | core_headers -> config (`:257-258`); atomic_hook, hardening, log_severity, dynamic_annotations -> config/core (`:46-48,93-95,106-108,238-240`); no_destructor -> config/nullability (`:118-120`); nullability/errno_saver -> config (`:60,130`); cpu_detect -> config (`:75-76`); prefetch/tracing -> config/core (`:972-974,1095-1097`); iterator_traits -> config/type_traits (`:1065-1067`); config has no deps (`:196-206`). |
| Numeric/type helpers | bits -> config/core/endian; int128 -> bits/config/core/compare; representation -> config -- `A/absl/numeric/BUILD.bazel:45-48,93-97,145-146`. source_location -> config/core/nullability; span -> algorithm/config/core/hardening/nullability/throw_delegate/weakly_mixed_integer/type_traits; optional/variant -> config/core/utility; compare -> config/core/type_traits -- `A/absl/types/BUILD.bazel:57-60,90-98,190-193,203-206,229-232`. |
| Other leaves | type_traits -> config/core (`A/absl/meta/BUILD.bazel:96-98`); memory -> core/type_traits (`A/absl/memory/BUILD.bazel:46-48`); utility -> config/core/type_traits (`A/absl/utility/BUILD.bazel:43-46`); algorithm -> config/core; algorithm:container -> algorithm/config/core/hardening/iterator_traits/type_traits (`A/absl/algorithm/BUILD.bazel:43-45,71-77`). |
| Function/cleanup/profiling helpers | function_ref -> any_invocable/config/core/type_traits/utility; any_invocable -> config/core/nullability/type_traits/utility (`A/absl/functional/BUILD.bazel:139-144,45-50`); cleanup -> cleanup_internal/config/core/hardening; cleanup_internal -> core/hardening/utility (`A/absl/cleanup/BUILD.bazel:41-44,56-60`); exponential_biased -> config/core (`A/absl/profiling/BUILD.bazel:81-83`). |

#### External modules: linkage versus BUILD loading

**Code-target edges above reach Abseil and gloop, not protobuf, tcmalloc, re2,
zlib or BoringSSL.** That conclusion concerns the inspected explicit library
graph, not every repository Bazel may load.

The distinction matters:

- `gloop/util/gtl/BUILD:15-18` loads protobuf's `"cc_proto_library"` and
  `"proto_library"` and rules_cc's C++ rules. These are package-loading
  dependencies, not protobuf runtime linkage from `:interval`.
- `gloop/BUILD:18-20` loads bazel_skylib `"string_flag"`, rules_cc
  `"cc_library"` and rules_license `"license"`.
- Abseil BUILD files load rules_cc; CCTZ's platform selections reference
  `@platforms` (`A/absl/time/internal/cctz/BUILD.bazel:63,75-76`).
- Gloop's module declares protobuf, tcmalloc, zlib, BoringSSL and re2 regardless
  of this slice (bcr.bazel.build/modules/gloop/20260708.rc1/MODULE.bazel:8-18:
  corresponding `bazel_dep` entries). Module presence is not proof that this
  target links their code.

**No gloop timer or thread target appears in the traversal.** However, Abseil
synchronization and time do: `A/absl/strings/BUILD.bazel:758-759` explicitly
lists `"//absl/synchronization"` and `"//absl/time"`. The synchronization target
compiles waiter and per-thread sources
(`A/absl/synchronization/BUILD.bazel:95-107`:
`"internal/create_thread_identity.cc"`, `"internal/pthread_waiter.cc"`,
`"mutex.cc"`, etc.).

Configured implicit dependencies, compiler-selected branches and the exact
emitted/link-retained object closure are UNVERIFIED without Bazel
analysis/build evidence.

### 2. Rule analysis

#### Intentional crashes and build mode

Our rule includes assertions, not just CHECK:

> "Production code ... has no ... `DCHECK*`, `abort()`, `assert()`,
> `std::terminate`" -- `docs/rules/style/no-intentional-crashes.md`.

Remaining crash sites require individual approval:

> "Every remaining crash site is one russ approved" -- same rule file,
> `no-intentional-crashes`.

**The complete directly inspected gloop crash-site list is one call:**

| Site | Can it fire on valid input? |
|---|---|
| `gloop/util/gtl/interval.h:473`: `assert(si_start < si_limit);` | Not with totally ordered endpoints and a callback satisfying the stated advancement requirement. Example violating that requirement: `[0,1).Split([](int s){ return s; })`. The precondition is explicit at `:254-255`: returned value must be "greater than the input value." Nevertheless, the assertion is an intentional crash site requiring approval. |

No CHECK, DCHECK, LOG(FATAL), abort, throw or catch appeared in the inspected
interval/heterogeneous-lookup implementation; `fprint.h` contains typedefs and
constants (`gloop/base/fprint.h:26-35`), and the support header performs
compile-time checks (`gloop/enforce_gloop_support.h:31-105`).

**DCHECK is active in the inspected default configuration:**

- Toolchain fastbuild: `T/toolchain/cc_toolchain_config.bzl:275`:
  `fastbuild_compile_flags = []`.
- Optimized mode explicitly adds `"-DNDEBUG"` at `:277-283`.
- Neither `.bazelrc` nor `user.bazelrc` selects optimized mode or supplies
  NDEBUG.
- Abseil maps DCHECK to CHECK under `#ifndef NDEBUG`:
  `A/absl/log/internal/check_impl.h:39-44`, quoting
  `ABSL_LOG_INTERNAL_CHECK_IMPL(condition, condition_text)`.

The repository itself records this expectation:

> "`DCHECK*` (a CHECK in this fastbuild)" -- `tools/banned_symbols.txt`.
> "the fastbuild does not define NDEBUG" -- the `__assert_fail` allow line
> of `tools/banned_symbols.txt`.

Changing to optimized mode is not a legitimate substitute for obtaining
crash-site approval; it also removes `Split`'s progress assertion while leaving
its callback contract unchanged (`interval.h:471-475`).

#### The Abseil closure is not crash-free

Examples actually read -- not an exhaustive inventory:

| Site | Quoted evidence / applicability |
|---|---|
| `A/absl/base/internal/raw_logging.cc:185-189` | "Abort the process after logging a FATAL message"; `abort();`. Fatal-log backend, not an endpoint-operation call. |
| `A/absl/base/internal/sysinfo.cc:242-247` | `clock_gettime(...)`; `ABSL_RAW_LOG(FATAL, "clock_gettime() failed: (%d)", errno);`. An environment failure, not necessarily invalid interval input. |
| `A/absl/strings/substitute.cc:62,72-77,88` | Fatal messages for "Invalid absl::Substitute() format string". Invalid formatting input; not called by Interval's own comparison methods. |
| `A/absl/synchronization/internal/kernel_timeout.cc:158` | `ABSL_RAW_CHECK(clock_gettime(c, &now) == 0, "clock_gettime() failed");`. Environment-failure path. |
| `A/absl/base/throw_delegate.cc` | Conditional throwing or fatal/abort implementations, detailed below. |

For the last file, all read no-exceptions fatal/abort branches are:

- Logic error: `:32-33,40-41`
- Invalid argument: `:48-49,56-57`
- Domain error: `:65-66,73-74`
- Length error: `:82-83,90-91`
- Out of range: `:99-100,107-108`
- Runtime error: `:116-117,124-125`
- Range error: `:133-134,141-142`
- Overflow: `:150-151,158-159`
- Underflow: `:167-168,175-176`
- Bad function call/allocation/array length: `:184,192,200`

The repeated quoted operations are `ABSL_RAW_LOG(FATAL, ...)` and
`std::abort()`, selected by `#ifdef ABSL_HAVE_EXCEPTIONS` / `#else`. Allocation
failure can occur independently of valid logical input; exact reachability from
particular Interval instantiations is UNVERIFIED.

Existing allowances are deliberately scoped: `tools/banned_symbols.txt`
permits Abseil-owned assertion frames and compiler exception landing pads;
its `allow abseil-cpp+/* ...` lines for `snprintf`, `strerror_r` and the like
permit specified Abseil object behavior. None constitutes a blanket
allowance for an assertion in a gtl function instantiated into a dcfs
object.

**UNVERIFIED:** the requested exhaustive list of every crash/assert site
throughout all transitive Abseil headers, sources and selected `.inc` files,
with valid-input reachability for each. Source searches returned more sites than
were individually inspected. No clean closure-wide crash audit is claimed.

#### Timers, sleeping and retries

Rules:

> "No timers in the codebase ... wait on the event." --
> `docs/rules/index-code.md`
> "No retry loops ... 'if you think one is necessary, come to me'." -- the
> rule `no-retry-loops`

The gloop interval implementation's only iterative algorithm is a progressing
split:

> `while (si_start < limit())` ... `si_start = std::move(si_limit);` --
> `gloop/util/gtl/interval.h:471-475`.

That is decomposition, not retrying failed work. No timer, sleep or thread is
started there.

The transitive Abseil sources do contain sleeping and timed waits:

- `A/absl/base/internal/sysinfo.cc:291`:

  > `while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}`

- `A/absl/synchronization/mutex.cc:201`:

  > `absl::SleepFor(sleep_time);`

- `A/absl/synchronization/internal/pthread_waiter.cc:96,102`:
  `pthread_cond_clockwait(...)`, `pthread_cond_timedwait(...)`.
- `A/absl/synchronization/internal/sem_waiter.cc:54,59`: `sem_clockwait(...)`,
  `sem_timedwait(...)`.

Existing allowances describe the CPU calibration and mutex behavior
(`tools/banned_symbols.txt`: "a measurement, not a wait"; "a contended
absl::Mutex cannot signal"). These are not new gloop scheduling facilities, but
the closure cannot honestly be described as containing no sleep, retry or
timed-wait machinery.

#### Banned symbols

The gate's scope is:

> "Symbols the shipped binary ... must not reference" --
> `tools/banned_symbols.txt`.

I searched the gloop closure headers for the listed source-level symbol
families: path resolution/filesystem, process creation/plugins, NSS/iconv,
thread creation, clocks, sleeps/timers/timed waits, SQLite busy handlers,
strerror, printf-family, abort/exit/assert/terminate, and fatal logging.

**Gloop result:** the runtime hazard found is the `assert` at `interval.h:473`;
the other listed families were absent from the inspected gloop header
implementations. The static support checks are not runtime aborts:
`enforce_gloop_support.h:100-105` uses `static_assert` and `#error`.

**Transitive examples:** clock_gettime, nanosleep, SleepFor, timed waits and
abort are present at the Abseil sites cited above. Their existing allowance
scope must be preserved, not enlarged by inference.

**UNVERIFIED:** an exhaustive, source-selected check for each banned pattern
over the entire Abseil closure, including all mangled-symbol equivalents, and
the resulting object references. Broad searches also found tests and unrelated
Abseil targets; those results were not treated as evidence that such targets
belong to this closure. This is not a substitute for
`//tools:banned_symbols_test`.

#### Exceptions

Our rule is:

> "No exceptions (0 `throw`/`catch`)" --
> `docs/rules/style/no-exceptions.md`.

The gloop interval code contains neither; its support header demands:

> `#error "Gloop does not support exceptions (use -fno-exceptions)"` --
> `gloop/enforce_gloop_support.h:103-105`.

That does not make the entire dependency graph exception-free. Abseil's
throw delegate conditionally throws, for example:

> `throw std::logic_error(what_arg);` -- `A/absl/base/throw_delegate.cc:29-33`.

`-fno-exceptions` is global (`.bazelrc`, row F471), so the abort branches of
`throw_delegate` are the ones selected; the `_ZSt9terminatev` allow row of
tools/banned_symbols.txt records that the symbol stays defined in the
prebuilt runtime. Whether `-funsigned-char`, if scoped to Interval consumers
only, changes any branch, and cross-configuration compatibility, are
UNVERIFIED.

#### Globals and `thread_local`

Our rule:

> "No globals, singletons or `thread_local` ...
> Shared state lives in `Context` ...
> or in an object the caller owns." -- `docs/rules/style/no-globals.md`.

Interval owns only:

> `T start_;` / `T limit_;` -- `gloop/util/gtl/interval.h:329-331`.

Heterogeneous lookup supplies aliases (`heterogeneous_lookup.h:30-54`). Fprint
contributes immutable namespace-scope constants:

> `static constexpr Fprint kIllegalFprint = 0;`
> `static constexpr Fprint kMaxFprint{0xFFFFFFFFFFFFFFFF};` --
> `gloop/base/fprint.h:30-31`.

Thus no mutable global or TLS is introduced by these gloop implementations. The
Abseil closure does contain such implementation state:

- `A/absl/base/internal/thread_identity.cc:72`:
  `thread_local ThreadIdentity* thread_identity_ptr = nullptr;`
- `A/absl/base/internal/sysinfo.cc:364,376`: static CPU-count/frequency state.
- `:500`: `static thread_local pid_t thread_id = GetTID();`

Exact selected-platform TLS implementation and complete global inventory:
UNVERIFIED. Allowlisting Interval cannot be read as permission to add
first-party global state.

#### One copy of each library

Rule:

> "The repository has at most one copy of any library" --
> `docs/rules/style/one-copy-of-each-library.md`.

Its scope is linked/loaded libraries (the same rule file;
`tools/repo_shape_libraries.txt` restates it). Existing rows already
designate both providers:

> `module:abseil-cpp | abseil-cpp | linked | linked by dcfs and by its tests`
> `module:gloop | gloop | linked | linked by dcfs` --
> `tools/repo_shape_libraries.txt`.

Using the existing modules would not require vendoring a second Interval or
Abseil. The known duplicate-provider exceptions are SQLite and zlib, not gloop
(`tools/repo_shape_one_copy.txt`: the two exception rows).

**UNVERIFIED:** configured provider/golden checks after an actual adoption.
Copying out the header to bypass support enforcement is not the alternative: the
header expressly says removal of the support include "is prohibited"
(`interval.h:15-18`).

#### Licences

Both primary licence files identify:

> "Apache License / Version 2.0, January 2004" -- `gloop/LICENSE:2-3`;
> `A/LICENSE:2-3`.

The gloop headers also state "Licensed under the Apache License, Version 2.0"
(`gloop/util/gtl/interval.h:3`, `gloop/util/gtl/heterogeneous_lookup.h:3`,
`gloop/base/fprint.h:3`, `gloop/enforce_gloop_support.h:3`).

Our declarations already cover them:

> `"@@abseil-cpp+": "Apache-2.0"`
> `"@@gloop+": "Apache-2.0"` -- `tools/licenses.json`.

Gloop's licence requires a licence copy (`gloop/LICENSE:95-96`), modification
notices (`:98-99`), retained source notices (`:101-105`), and NOTICE
attribution if included (`:107-116`). No NOTICE file was found in the supplied
pinned gloop tree. Our inventory gives the same shipping obligations for both
libraries (`docs/licenses.md`: "Give recipients a copy of the licence ... carry
any NOTICE file").

The dependency traversal does not introduce a protobuf/tcmalloc/re2/zlib code
licence into this particular slice. Runtime/toolchain licences remain those
already inventoried: LLVM's exception and glibc/Linux-header terms
(`docs/licenses.md`).

**UNVERIFIED:** a per-file licence-exception audit of every transitive Abseil
source and the actual configured licence-gate result.

### 3. What would use it today?

**Nothing identified in today's dcfs implementation warrants adopting this
header.** In particular, the suggested "dirty set's byte ranges" do not describe
this checkout's dirty set.

| Candidate, `path:symbol` | What it does; replacement assessment |
|---|---|
| `dcfs/schema.sql:dirty` | "every inode whose cached attributes, dentries ... symlink target or xattrs" changed. Schema is `inode INTEGER PRIMARY KEY`, `atime_only ...`. **Inode membership, not byte extents; no replacement.** |
| `dcfs/metadata_cache.h:MarkDirty`, `ListDirty`, `ClearDirty` | `MarkDirty` accepts `std::span<const InodeId>`; snapshot stores `std::vector<InodeId> dirty` (`dcfs/metadata_cache.h:SyncSnapshot`). **Not interval algebra.** |
| `dcfs/metadata_cache.cc:ListDir` | "each is a range scan with no sort"; SQL query takes `dir, cursor, limit`. **Database index traversal, not a stored half-open value interval.** |
| `dcfs/metadata_cache.h:IsStub` | `return id < 0;`, encoding the stub half of the inode namespace. **One predicate; Interval adds no missing abstraction.** |
| `dcfs/dir_cache_fs.cc:CursorFromOffset` | `return off >= 2 ? off - 2 : 0;`; reserves two directory cookies. **Cookie translation, not interval operations.** |
| `dcfs/backing.cc:ReadFile`, `WriteFile` | Partial-I/O loops advance `total`, passing `size - total` and `offset + total`. **Superficial remaining-range resemblance.** Interval does not replace the I/O, error returns or short-I/O accounting. |
| `dcfs/backing.cc:FallocateFd`, `CopyFileRangeFd` | Forward offsets and lengths to backing calls. **Not a range-coalescing implementation to deduplicate.** |
| `dcfs/dir_cache_fs.cc:DirCacheFS::CopyFileRange` | "Whatever the backing filesystem says is replied ... EINVAL for overlapping ranges". **Do not replace backing-owned validation with Interval semantics.** |
| `dcfs/dir_cache_fs.cc:SyncDue`, `MaybeSyncNow` | Duration comparisons and `ctx_.clock->TimeNow()`. **A time cadence, not an endpoint-range helper needing union/difference.** |
| `tools/style_checks.py:enclosing_function` | `first <= line <= last` selects the innermost function. **A genuine containment-shaped operation**, but inclusive endpoints in Python; this C++ header is not a drop-in replacement. |
| `tools/dedup/ir_groups.py:duplicates` | Bisects instruction starts, then checks `position > spans[at][1]`. **Inclusive instruction spans in Python; no direct replacement.** |
| `tools/gated_files.cc:RangeCommits` | Uses Git ancestry: `git rev-list --reverse ... --not ...`. **Not a total-order numeric interval.** |
| `bench/dcfs_bench.cc:BM_Recovery` | Search hit passes `"--sync_interval_sec=100000"`. **Configuration, not extent logic.** |
| `test/qemu/guest/kernel_facts_test.cc:Make` | Range-related code forwards a four-byte copy through `backing::CopyFileRange`. **An operation stimulus, not interval manipulation.** |

The dcfs search found offset forwarding, SQL scans, directory cookies, inode
namespace boundaries and timing -- not an extent-coalescing data structure.
`SpanningUnion` would also be unsuitable for representing disjoint dirty extents
because it deliberately returns the smallest interval containing both
(`gloop/util/gtl/interval.h:219-223`).

Repository-wide absence beyond the searched `dcfs/`, `tools/`, `bench/`, `test/`
paths is UNVERIFIED; no broader claim is made.

### 4. Would the build pass?

**Source-based prediction: not unchanged on the configured Linux x86-64
toolchain. Actual compilation is UNVERIFIED.**

| Requirement | Evidence and dcfs comparison |
|---|---|
| Clang >=21, C++20 | Gloop emits those errors at `gloop/enforce_gloop_support.h:31-40`. dcfs sets `cxx_standard = {"": "c++20"}`, `llvm_version = "22.1.8"` (`MODULE.bazel`). Compatible declarations. |
| Linux, 64-bit x86-64/ARM64 | Gloop checks these at `:55-66`; dcfs configures `"linux-x86_64"` (`MODULE.bazel`). Compatible declaration. |
| Kernel headers >=6.6, glibc >=2.39, libc++ >=21 | Checks at `:69-93`; our inventory states Linux UAPI 6.12.107, glibc 2.41 and LLVM runtimes 22.1.8 (`docs/licenses.md`). Actual selected headers/macros **UNVERIFIED**. |
| **Unsigned plain char** | `:100-101`: `static_assert((char)-1 > 0, "...use -funsigned-char")`. Our build (`MODULE.bazel`, `.bazelrc`, the toolchain defaults) sets no such flag. Gloop's own `gloop/.bazelrc:12` sets `--copt=-funsigned-char`, but a dependency's `.bazelrc` does not apply to a dcfs build (UNVERIFIED). |
| **Exceptions disabled** | `:103-105`: checks `__EXCEPTIONS` / `__cpp_exceptions`, then errors. Our `.bazelrc` already sets `-fno-exceptions` for target and host C++ builds (row F471, dated 2026-11-03, still open). Gloop's own `gloop/.bazelrc:9` sets it too, but that file does not apply to a dcfs build (UNVERIFIED). |

The compiler's generated default configuration adds sysroot/link/runtime
settings, not these flags:

> `--sysroot=...`, `-fuse-ld=lld`, `--rtlib=compiler-rt`,
> `--unwindlib=libunwind` -- `third_party/llvm/llvm.bzl`.

Neither `:interval` nor its support target supplies corrective copts
(`gloop/util/gtl/BUILD:289-301`; `gloop/BUILD:36-42`).

A future request therefore needs a deliberate flag/configuration proposal,
including whether dependencies change char signedness (exception mode is
already `-fno-exceptions` in our `.bazelrc`, row F471). "Header-only" does
not avoid these requirements.

Merely updating to the newest supplied final does not remove the main semantic
concerns:

- `final:gloop/util/gtl/interval.h:47-50` still says ordering is "buggy" and
  "inconsistent with operator==".
- `final:gloop/util/gtl/interval.h:489` still contains
  `assert(si_start < si_limit);`.

The final release's complete closure/build compatibility is UNVERIFIED here.

### 5. Recommendation (GPT 6.1 Sol, 2026-11-04)

REJECT now, rather than grant a speculative allowance with no consumer. The
alternative is to keep the existing inode sets, backing-offset forwarding and
small predicates: the dirty schema tracks inodes, not extents
(`dcfs/schema.sql`); backing overlap errors remain backing-owned
(`dcfs/dir_cache_fs.cc`). Interval supplies useful single-range
algebra, but also acknowledged empty-ordering inconsistency
(`interval.h:47-50`), a non-streaming split/assert (`:468-477`), mandatory
compiler-mode changes (`enforce_gloop_support.h:100-105`), and a larger Abseil
machinery closure than the endpoint API suggests
(`A/absl/strings/BUILD.bazel:745-759`). Those costs presently replace no
identified implementation.

A new allowlist request should provide:

1. A concrete consumer and deletion/replacement, with endpoint and
   empty-range semantics specified.
2. Explicit flag approval, preserving the support header rather than
   bypassing it.
3. A decision about `Split`: prohibit its use mechanically, or obtain
   individual crash-site approval. Merely promising valid callbacks does not
   satisfy the quoted crash rule.
4. Rules for empty intervals, ordering and arithmetic, including
   representable endpoint differences and whether gap-spanning union is
   intended.
5. The completed transitive source audit and configured
   banned-symbol/licence/provider checks.
6. Tests at adoption time, with the required literal-target logs; none were
   run or invented for this research-only job.

#### Unchecked points -- UNVERIFIED

- Isolated gloop-pin closure against its requested Abseil 20260107.1.
- Configured implicit/toolchain dependencies and exact emitted/link-retained
  objects.
- Every transitive Abseil crash/assert site and its valid-input reachability.
- Every banned-symbol pattern against the entire precisely selected
  source/header closure; resulting binary references.
- Complete selected-platform TLS/global inventory.
- Per-file licence exceptions throughout the transitive closure and configured
  licence/provider gate results.
- Actual compile, warning, link, sanitizer, test and coverage outcomes.
- ABI/behavior consequences of changing char signedness across the build.
- Complete newest-final closure and compatibility.
