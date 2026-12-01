# gloop allowlist: what an allowlist-only adoption would cost (2026-11-03)

Researched by: nvidia/z-ai/glm-5.3-flash
Fact-checked by: max/claude-haiku-5-5#low

By Milner (foreman-12) for Main and russ. Authored by GLM 5.3 Flash (a free
model), fact-checked by Claude Haiku 5.5 against the pinned gloop 20260708.rc1,
20261006.0 and our tree. The fact checker's corrections follow the report; where
the two differ, the correction is what the fact checker found in the sources.
Research for russ's provisional ruling of
2026-11-03 ("adopt only parts of gloop, on an allowlist-only basis"); the
ruling is his to finalize (F436).

## The report (GLM)

### (a) Mechanical enforcement: visibility wrapper vs a query-checked allowlist

**A visibility wrapper is not available without modifying gloop.** Visibility is
declared in each gloop package's own BUILD file: `gloop/util/gtl/BUILD:22`
`default_visibility = ["//visibility:public"]` (same at
`gloop/util/os/core/BUILD:22`, and 64 `default_visibility` declarations across
gloop's 69 BUILD files, most `public`); `gloop/BUILD:24` is
`default_visibility = ["//visibility:private"]` only for the root package. Bazel
evaluates visibility from the attribute at the target's definition; the
depending module cannot tighten it. The only upstream-declared restriction we
get for free is on the guard target itself: `gloop/BUILD:39-41`
`visibility = ["@gloop//gloop:__subpackages__"]` -- so no first-party target can
depend on `//gloop:enforce_gloop_support` directly, only on real targets. Two
bypasses exist and both are excluded: (1) Bzlmod root-module overrides can carry
patches (the survey documents the mechanism working only from the root module --
docs/plan/notes/gloop-survey-2026-11-03.md, "overrides apply only to the
root module"), but that is a carried patch to a third-party dep, which F115
rejects ("F115 rejects carried patches... Do not reintroduce them as a
build-time workaround", docs/plan/phases/25-style-convergence.md) and which
`docs/rules/style/carried-third-party.md` makes expensive ("if we modify it at
all, all of it must be changed to match our rules, including TDD"); (2) upstream
says the same thing itself -- abseil ships gloop visibility grants *into*
abseil, not out of gloop: the fetched pin's `abseil-cpp+/MODULE.bazel:46-51`
says "Note: Gloop is NOT a dev_dependency, but should never be used directly. It
is only included here so that we can give visibility into Abseil internals."
with `repo_name = "do_not_use_for_gloop_visibility_only"`, and specific absl
targets name gloop in their visibility lists (e.g.
`absl/container/BUILD.bazel:721-724`, `:common` visible to
`@do_not_use_for_gloop_visibility_only//gloop/util/gtl:__pkg__`). Direction of
control is upstream's; ours must be a check.

**The cheapest mechanical form is the existing genquery-golden-test pattern,
plus repo_shape list discipline.** The repo already does exactly this shape for
shipped deps: `//dcfs:linked_deps` is a `genquery` over
`deps(//dcfs:main) + deps(//dcfs:main_static)` with
`--noimplicit_deps --consistent_labels` (dcfs/BUILD.bazel), compared
by `//tools:shipped_deps_test` (tools/BUILD.bazel) against the golden
`dcfs/shipped_deps.txt`, whose message makes an addition a deliberate edit
(tools/shipped_deps.py, "a new dependency in the shipped binary is a
deliberate edit of dcfs/shipped_deps.txt"). For an allowlist, two goldens and
one list file:

1. Dependents golden -- a genquery in the style of `//tools:test_graph`
   (tools/BUILD.bazel, which runs `deps(set(...))` over a root list)
   with expression `kind("cc_.* rule", rdeps(<our roots>, @gloop//...))` --
   `rdeps` is the authoritative reverse-dependency function and `bazel query` is
   our named authoritative model (docs/rules/index-code.md). Golden file:
   every first-party target that transitively reaches any gloop label.
2. Closure goldens -- one genquery `deps(@gloop//<target>)` per allowlisted
   gloop target (see (b)).
3. `tools/gloop_allowlist.txt` in the pipe-row format `repo_shape.py`
   already parses generically (`pipe_rows`, tools/repo_shape.py, rows
   of fixed width, `#` comments skipped) and in the spirit of
   `tools/repo_shape_libraries.txt` ("the list only shrinks",
   tools/repo_shape_libraries.txt). Example row (dependent label
   illustrative):

```text
# FORMAT, one row per (first-party dependent, gloop target) pair:
#   dependent | gloop target | approved | why
//dcfs/status:status_test | @@gloop+//gloop/util/gtl:interval | F436 | header-only
#   (why: tools/gloop_closure_interval.txt records a closure of abseil+gloop
#   only, with no protobuf, tcmalloc or timers)
```

repo_shape.py gets a small offline part (row shape + that every closure golden
named in the list exists), exactly as `one_copy_closure` already reads
`dcfs/shipped_deps.txt` offline (tools/repo_shape.py); the truth stays
in the Bazel test. A rule text would carry `mechanized:` pointing at the check,
as the one-copy rule does (docs/rules/style/one-copy-of-each-library.md,
`mechanized: repo_shape:one_copy_of_each_library`).

### (b) Transitive closure from BUILD files: the example `gtl:interval`

The target exists: `gloop/util/gtl/BUILD:289-301` (pin),
`hdrs = ["interval.h"]`, deps `:heterogeneous_lookup`,
`//gloop:enforce_gloop_support`, and five absl targets. Walking the deps lists:

- `:heterogeneous_lookup` (gloop/util/gtl/BUILD:277-287) -> the guard +
  `@abseil-cpp//absl/container:common` (absl/container/BUILD.bazel:716-729, deps
  `//absl/meta:type_traits`, `//absl/types:optional`).
- The guard (gloop/BUILD:36-42) is one header, `enforce_gloop_support.h`.
- `@abseil-cpp//absl/strings` -- compiled (absl/strings/BUILD.bazel, lines
  53-74: ascii, charconv, escaping, numbers, str_cat, str_split, substitute
  ...), deps all `//absl/*` (lines 101-121).
- `@abseil-cpp//absl/strings:cord` -- compiled (absl/strings/BUILD.bazel,
  lines 679-683); its 26 deps are all `//absl/*` except
  `"@do_not_use_for_gloop_visibility_only//gloop/base:fprint"` (line 717)
  -- which loops back into gloop as header-only `gloop/base:fprint`
  (gloop/base/BUILD:1571-1576, `hdrs = ["fprint.h"]`, deps the guard only).
  cord also reaches `//absl/crc:crc32c` (line 708) and, via `cordz_handle`
  -> `//absl/synchronization` (line 732), `kernel_timeout_internal` ->
  `//absl/time` (absl/synchronization/BUILD.bazel:72-76).
- `@abseil-cpp//absl/strings:str_format` -> `:str_format_internal`, compiled
  (absl/strings/BUILD.bazel:1388-1414).

**Finding: even this smallest plausible target has a closure of many
targets (not counted: no query was run) -- all abseil-cpp and gloop, including
compiled strings/cord/crc32c/str_format/synchronization objects and absl/time --
and the hand-walk is already error-prone.** No protobuf, no tcmalloc, no timer
target appears in the deps lists quoted above (protobuf rides on
`gloop/util/status:status`, gloop/util/status/BUILD:191-216; tcmalloc on
`:thread`/`util/gtl:unique_array` per the survey table,
docs/plan/notes/gloop-survey-2026-11-03.md). I could not produce the definitive
flat closure because the job forbids running Bazel; the authoritative form is
`bazel query --output=label deps(@gloop//gloop/util/gtl:interval)`
(rule-authoritative-model, docs/rules/index-code.md), which is exactly what the
closure golden of (a) records.

**Yes -- the check must verify each allowlisted target's closure against a
recorded closure.** Three reasons from evidence: (1) the existing goldens do not
cover it -- `dcfs/shipped_deps.txt` and the `tools/licenses.json` walk cover
only the shipped binaries (`//dcfs:main`, `//dcfs:main_static`,
dcfs/BUILD.bazel; tools/licenses.json:_comment, "deps() of every cc_binary that
is not testonly"), so a gloop target used by a test or tool changes closure
silently;
(2) `one_copy_of_each_library` catches a *new module* in `MODULE.bazel.lock`
(tools/repo_shape.py) but not a new *label inside a known module* (protobuf
becoming linked is invisible: `module:protobuf` is already "linked",
tools/repo_shape_libraries.txt); (3) the rule analysis behind an approval was
done against a specific closure, and (c) shows pins do change closures.

### (c) A pin bump changes an allowlisted target's deps -- three comparisons

| target | 20260708.rc1 | 20261006.0 | change |
|---|---|---|---|
| `gloop/util/gtl:interval` | gloop/util/gtl/BUILD:289-301 | :301-313 | identical dep list (shifted lines only) |
| `gloop/util/os/core:syscalls` / `:cpu_set` | gloop/util/os/core/BUILD:26-35 / :63-74 | :26-35 / :63-74 | identical (`cpu_set` keeps `@protobuf//:protobuf_lite`, :72) |
| `gloop/util/status:status` | gloop/util/status/BUILD:191-216 | :194-220 | **changed**: rc1 has `"@abseil-cpp//absl/base:raw_logging_internal"` (:196) which the final drops; the final adds `"@googleapis//google/rpc:status_cc_proto"` (:216), a **new repository** |

And the module graph moved even where gloop's BUILD is byte-identical: the BCR
pin bumps abseil-cpp 20260107.1 -> 20260817.0 and protobuf 35.0 -> 36.0.bcr.1
and adds googleapis + grpc
(bcr.bazel.build/modules/gloop/20260708.rc1/MODULE.bazel:7-8 vs
bcr.bazel.build/modules/gloop/20261006.0/MODULE.bazel:7-8,19-22, "grpc provides
Starlark rules for compiling StatusProto related code", :21). So an unchanged
gloop BUILD does not mean an unchanged closure: the abseil side moved a whole
version.

**What a recorded-closure check would do on a bump:** the closure genquery
output changes, `//tools:gloop_closure_*_test` fails with a diff (the
`tools/shipped_deps.py:compare` comparison pattern), and the message says a
changed closure is a deliberate edit -- same discipline as `shipped_deps` and
the "the list only shrinks" rows. Who must react: the agent doing the pin bump.
It must re-record the goldens, re-verify the rule checklist against the new
closure, and -- per russ's provisional ruling -- bring a new allowlist request
rather than working around: on the 20261006.0 bump alone, `module:googleapis`
and `module:grpc` enter the lock with no rows in
tools/repo_shape_libraries.txt, which the check refuses ("refuses a pin with no
row", tools/repo_shape_libraries.txt; enforced at
tools/repo_shape.py), and their licences are unread today
(unverified).

### (d) Build flags gloop expects: enforced per header, applicable per target

The guard, quoted (gloop/enforce_gloop_support.h, identical in both pins --
same line numbers in 20261006.0):

- clang >= 21: :35-36 `#if !defined(__clang_major__) || __clang_major__ < 21` /
  `#error "Gloop requires Clang 21 or later."`
- C++20: :39-40 `#if !defined(__cplusplus) || __cplusplus < 202002L` /
  `#error "Gloop requires C++20 or later."`
- kernel >= 6.6: :69-70 `#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 6, 0)` /
  `#error "Gloop requires Linux kernel 6.6 or later."`
- libc++ >= 21: :86-87
  `#if !defined(_LIBCPP_VERSION) || _LIBCPP_VERSION < 210000` /
  `#error "Gloop requires libc++ 21 or later."`
- glibc >= 2.39: :91-93
  `#if` on `__GLIBC__` and `__GLIBC_MINOR__` being below 2.39
  / `#error "Gloop requires glibc 2.39 or later."`
- `-funsigned-char`: :100-101
  `static_assert((char)-1 > 0, "Gloop does not support signed chars (use -funsigned-char)");`
- `-fno-exceptions`: :103-104
  `#if defined(__EXCEPTIONS) || defined(__cpp_exceptions)` /
  `#error "Gloop does not support exceptions (use -fno-exceptions)"`

gloop/README.md states the same matrix and flags
(gloop/README.md:62,70,73-74,89-90: "`-fno-exceptions` - C++ exceptions are not
supported in Gloop code", "`-funsigned-char` - The char type is assumed to be
unsigned"). The kernel check
is compile-time against the sysroot's UAPI headers (`<linux/version.h>` :23-24),
not the runtime kernel; ours is 6.12.107 (MODULE.bazel), so it passes even
though the *tested* kernel rule is separate (docs/rules/index-code.md).
Nothing in gloop's BUILD files sets these flags (grep over
`--include=BUILD --include=*.bzl` for both flags: no match), so the including
build must supply them.

**Per header -- yes.** 484 of gloop's 487 `.h` files include the guard (grep -L
over `find gloop -name '*.h'`: only the guard itself, `gloop/base/file_toc.h` --
which includes only `<stddef.h>` -- and `gloop/examples/example/example.h`,
dev-only); `gloop/util/gtl/interval.h:18` is
`#include "gloop/enforce_gloop_support.h"`. So only TUs that (transitively)
include a gloop header hit the `#error`/`static_assert`s, and only those targets
need the flags.

**Per target -- yes; our toolchain config supports scoping.** Our toolchain:
clang 22.1.8 with C++20 and builtin libc++ (MODULE.bazel,
`cxx_standard = {"": "c++20"}`, `llvm_version = "22.1.8"`,
`stdlib = {"": "builtin-libc++"}`; third_party/llvm/README.md). Against the
matrix: clang 22 >= 21 (ok), libc++ of LLVM 22 >= 21 (ok), C++20 (ok), sysroot
glibc 2.41-12+deb13u4 (MODULE.bazel) >= 2.39 (ok), UAPI 6.12 >= 6.6 (ok).

**Our builds set one of the two flags today.** `.bazelrc` sets
`-fno-exceptions` for target and host C++ builds (`--cxxopt` and
`--host_cxxopt` lines; row F471, dated 2026-11-03 and still open, so the
flag is set while the row is open).
Nothing sets `-funsigned-char`: grep
of `.bazelrc`, `user.bazelrc`, all BUILD/bzl files, and the pinned compiler
config files finds no occurrence; the fetched `+llvm_distribution+dcfs_llvm/bin/clang.cfg:1-6` and
`clang++.cfg:1-7` set only sysroot/lld/compiler-rt/libunwind/libc++ flags.
So `-funsigned-char` is the one flag to scope:
- Our targets: `copts = ["-funsigned-char"]` on the first-party `cc_*`
  targets that include a gloop header (dcfs already uses per-target `copts`,
  e.g. dcfs/BUILD.bazel), or a `--per_file_copt` matching our files.
- gloop's own compiled sources: the established per-repository scoping
  mechanism is `--per_file_copt` with a repo pattern -- `.bazelrc:liburing`
  already does this: `build --per_file_copt=liburing[+]/@-Wno-unused-parameter`,
  `build --per_file_copt=google_benchmark[+]/@-Wno-thread-safety-analysis`. The
  same line for `gloop[+]/` with `-funsigned-char` covers gloop's `.cc` files
  without touching anything else (the `--per_file_copt` mechanics are documented
  at `.bazelrc:Warnings`).

**What would break globally:** (i) nothing new from `-fno-exceptions`: it is
already global (`.bazelrc`, row F471, dated 2026-11-03 and open), and no
banned-symbol allow line exists for exception landing pads: the
`_ZSt9terminatev` allow row of tools/banned_symbols.txt covers only the
prebuilt C++ runtime, which still defines the symbol with exceptions disabled
in source builds, and no scanned object references it. (ii)
`-funsigned-char` flips plain `char` from signed (the
x86-64 default, hence the guard's `static_assert((char)-1 > 0)` failing
today) in every TU compiled by the build, ours and third-party's; I found no
first-party site relying on it today (grep for `SCHAR_MIN|SCHAR_MAX|(char)-1`
over dcfs/tools/bench/test: no matches), and the audit obligation is the
same shape as the one for `-fno-exceptions`. That breakage is not required
if the flag stays scoped to the targets that include gloop headers, so
scoping keeps the flag
out of every other target and out of the third-party code.

### (e) One-copy and licences for a small allowlisted target

**What `gtl:interval` would link:** only abseil-cpp objects (strings, cord,
crc32c, str_format_internal, synchronization internals, time) -- all in an
already-linked module
(`module:abseil-cpp | abseil-cpp | linked | linked by dcfs and by its tests`,
tools/repo_shape_libraries.txt); gloop itself is already a linked provider
row (`module:gloop | gloop | linked | linked by dcfs`) and already declared
(`"@@gloop+": "Apache-2.0"`, tools/licenses.json; Apache-2.0 read from
`gloop/LICENSE:2-3` "Apache License Version 2.0, January 2004";
docs/licenses.md). **No new library, no new licence, no SBOM edit for an
abseil-only gloop target.** By contrast, an allowlist of `gloop/util/status:*`
(or anything whose closure reaches `:status`) links the protobuf runtime into
the consumer: protobuf is BSD-3-Clause and already declared
(`"@@protobuf+": "BSD-3-Clause"`, tools/licenses.json:decl; docs/licenses.md)
but is *not* in pins.json's `shipped` section (tools/sbom/pins.json), so
linking it into a shipped binary triggers edits; and on the 20261006.0 pin
`:status` adds `@googleapis//google/rpc:status_cc_proto`
(gloop/util/status/BUILD:216), whose label and licence are unverified (not
read).

**Checks a new linked dep triggers, and the edit each demands:**
- `//tools:shipped_deps_test` (only for shipped binaries): row in
  `dcfs/shipped_deps.txt` + `shipped` entry in tools/sbom/pins.json
  (dcfs/shipped_deps.txt; tools/sbom/pins.json:_comment
  "tools/sbom/sbom_test.py fails when a pin has no entry here").
- `//tools:gpl_link_test`: a `decl` line in tools/licenses.json for every new
  label in the walk -- "A label with no declared licence is a failure (declare
  it)" (docs/licenses.md; its how-to for declaring a licence); gloop and
  abseil already have theirs.
- `repo_shape.one_copy_of_each_library`: a row in tools/repo_shape_libraries.txt
  for every new provider pin (module/repository/toolchain/deb), `linked` or
  `outside`; a second *linked* provider additionally needs a
  tools/repo_shape_one_copy.txt row with an open F-row or plan step
  (docs/rules/style/one-copy-of-each-library.md; enforced
  tools/repo_shape.py). googleapis/grpc on a bump would need rows here
  first.
- `docs/licenses.md` (generated; edit `docs/rules/licenses/_sections.md`,
  docs/licenses.md): the inventory row and, on shipping, the obligations
  table (docs/licenses.md pattern).

### (f) Cost of reviewing a request, and its shape

Steps per request, with what is already mechanical:

| step | how | scriptable? |
|---|---|---|
| closure of the requested gloop target | genquery `deps(...)` -> golden diff | yes, exists as a pattern (dcfs/BUILD.bazel, tools/shipped_deps.py) |
| dependents of gloop in the tree | genquery `rdeps(...)` -> allowlist golden diff | yes, same pattern |
| rule conflicts in the closure | read the closure against the code index (timers, crashes, retries, raw syscalls, EINTR, paths -- docs/rules/index-code.md); linked-symbol side already mechanized by `//tools:banned_symbols_test` (tools/banned_symbols.txt) | partial: a genquery `deps(...) intersect @gloop//gloop/thread/...`-style filter is scriptable; the judgement is human |
| build flags | guard enforces at compile time; scoped copts/per_file_copt line | yes (the compiler is the check) |
| one-copy | `repo_shape.one_copy_of_each_library` + row edits | yes, exists |
| licences/SBOM | `gpl_link_test` + `sbom_test` + row edits in licenses.json / pins.json / shipped_deps.txt / _sections.md | yes, exist |
| approval | russ's ruling recorded in the row | human |

So the marginal review cost of a request is: run the two genqueries, read the
closure diff against the rules index, make the row edits the existing tests
name, and present it. Proposed request shape (fields): `id` (F-row), `gloop pin`
(tag + source.json sha), `gloop target(s)` (exact labels), `recorded closure`
(genquery output, at request time), `proposed dependents` (first-party
targets/packages), `build-flags plan` (the copts/per_file_copt lines),
`rules checklist` (one verdict + evidence per rule the closure touches),
`edits carried` (allowlist row, closure golden, one-copy rows, licence decls,
SBOM rows), `decision` (russ: date + quote).

### Summary for russ

| question | finding | evidence | open point for russ |
|---|---|---|---|
| (a) how to enforce | Not by visibility: gloop's packages are `public` by their own BUILD files and Bazel has no downstream tightening; a root-module patch/override is mechanically possible but is exactly the carried patch F115 rejects. Enforce with the existing genquery-golden-test pattern: `rdeps` golden of every first-party target reaching `@gloop//...` + a pipe-row allowlist file in repo_shape list style | gloop/util/gtl/BUILD:20-24; gloop/BUILD:39-41; docs/plan/phases/25-style-convergence.md; dcfs/BUILD.bazel; tools/shipped_deps.py; tools/repo_shape.py | Do you want the allowlist at target granularity (precise, more rows) or package granularity (fewer rows, looser)? |
| (b) closure | `gtl:interval` -- the smallest credible target -- still closes over many abseil+gloop targets (not counted) (strings, cord, crc32c, str_format_internal, synchronization -> absl/time), no protobuf/tcmalloc; hand-walking is unreliable, so the check should record and verify each allowlisted target's closure golden (`bazel query deps(...)`) | gloop/util/gtl/BUILD:289-301; absl/strings/BUILD.bazel:677-719 (:717 gloop dep, :732 synchronization); absl/synchronization/BUILD.bazel:72-76; docs/rules/index-code.md | Approve closure-golden verification as part of the allowlist rule, or rely on shipped-binary goldens only (which miss test/tool-only use)? |
| (c) pin bump | Deps change between pins in both directions: `:status` lost `raw_logging_internal` and gained `@googleapis//...` (a new repository); `interval` and `os/core` are unchanged -- but the module graph under them moved (abseil 20260107.1->20260817.0, +googleapis +grpc). A recorded-closure check fails on the bump; the bumper must re-record and re-request if a boundary is crossed; googleapis/grpc have no one-copy rows today and unread licences | gloop/util/status/BUILD:191-216 vs :194-220; bcr.bazel.build/modules/gloop/20260708.rc1/MODULE.bazel (lines 7-8) vs bcr.bazel.build/modules/gloop/20261006.0/MODULE.bazel (lines 7-8, 19-22); tools/repo_shape_libraries.txt | Should a bump that changes any allowlisted closure automatically reopen the request with you, per your provisional ruling? |
| (d) flags | Guard requires clang>=21, C++20, kernel>=6.6 (compile-time vs UAPI), libc++>=21, glibc>=2.39, `-funsigned-char`, `-fno-exceptions`; 484/487 headers include it, so only gloop-including TUs need the flags; our toolchain satisfies every version bound and sets `-fno-exceptions` (`.bazelrc`, row F471, dated 2026-11-03, open) but **not `-funsigned-char`** (no occurrence in .bazelrc, BUILD/bzl, or the pinned clang.cfg/clang++.cfg); per-target `copts` + a `gloop[+]/` `per_file_copt` (the existing liburing/google_benchmark pattern) applies them scoped; global `-funsigned-char` would flip char signedness in all third-party TUs | gloop/enforce_gloop_support.h:35-105; gloop/README.md:84-90; MODULE.bazel; .bazelrc:Warnings,liburing; dcfs_llvm bin/clang.cfg:1-6, clang++.cfg:1-7 | Scope `-funsigned-char` to the targets that include gloop headers now, or decide it tree-wide first -- which ordering do you want? |
| (e) one-copy/licences | An abseil-only gloop target adds no library, no licence row, no SBOM edit (abseil and gloop already linked rows and declared, Apache-2.0 both); a `:status`-reaching target links protobuf (declared BSD-3-Clause but not in pins.json `shipped`) and, on the new pin, googleapis (undeclared, licence unverified). Per request: shipped_deps.txt row + pins.json entry + licenses.json decl + repo_shape_libraries row (+ one_copy row if a second linked provider) + a docs/rules/licenses/_sections.md row | tools/repo_shape_libraries.txt; tools/licenses.json; tools/sbom/pins.json; docs/licenses.md; docs/rules/licenses/_sections.md | None blocking for abseil-only targets; for anything reaching `:status`, want me to read googleapis/grpc licences before the first such request? (unverified today) |
| (f) request cost | One request ~ two genqueries + a closure-vs-rules read + the row edits the existing tests already demand; scriptable except the rules read and your approval; proposed fields: id, pin (tag+sha), gloop target(s), recorded closure, dependents, flag plan, rules checklist, edits carried, decision | dcfs/BUILD.bazel; tools/BUILD.bazel; tools/banned_symbols.txt; docs/rules/style/one-copy-of-each-library.md | Ratify the request template above as the form allowlist requests must arrive in |

Delegated: none (the brief names no delegation lane).


## Fact-check corrections (Haiku)

### Counts per section

| section | checked | confirmed | wrong or unsupported | not checked (UNVERIFIED) |
|---|---|---|---|---|
| preamble | 4 | 3 | 1 (mechanism wording) | 0 |
| (a) enforcement | 17 | 17 | 0 | 0 |
| (b) closure | 17 | 15 | 1 (licence-walk scope) | 1 (the target count, which no query settled) |
| (c) pin bump | 12 | 11 | 1 (imprecise "byte-identical"), 1 omission | 0 |
| (d) flags | 21 | 16 | 2 (repo hits; omitted .bazelrc) | 3 (compiler behaviour, `per_file_copt` pattern) |
| (e) one-copy and licences | 18 | 14 | 2 (omitted tcmalloc row; overclaim) | 2 (googleapis label and licence) |
| (f) request cost | 7 | 5 | 1 (EINTR cite), 1 mis-cited range | 1 (`deps intersect` filter, not run) |
| **total** | **~96** | **~81** | **~10** | **~7** |

### Wrong or unsupported claims, with corrections

1. **Preamble.** gloop reaches the shipped binaries only as headers, through
   a normal dependency, not a visibility one.
   - Found: `docs/licenses.md` says only "`gloop+` appears only as an include
     directory." `dcfs/shipped_deps.txt` lists `gloop+` as a linked
     repository.
   - The path is a normal dependency, not a visibility dependency:
     `absl/strings/BUILD.bazel:717` has `cord` depend on the header-only
     `@do_not_use_for_gloop_visibility_only//gloop/base:fprint`.
   - Correction: "gloop contributes only headers to the shipped binaries,
     reached through `absl/strings:cord`'s header-only dependency on
     `gloop/base:fprint` (`absl/strings/BUILD.bazel:717`;
     `docs/licenses.md`)."

2. **(b) item 1, licence walk.** The report says `tools/licenses.json` covers
   "only the shipped binaries (`//dcfs:main`, `//dcfs:main_static`,
   `dcfs/BUILD.bazel`)."
   - Found: `dcfs/BUILD.bazel` is the `linked_deps` golden, a different
     check. The licence walk is `tools/BUILD.bazel`
     (`shipped_link_inputs`), whose scope is
     `SHIPPED_BINARIES + _TEST_FIRST_TOOL_LINK_DEPS`. `SHIPPED_BINARIES` starts
     at `tools/BUILD.bazel` and also includes `//test/qemu:pressure_probe`
     and `//tools:banned_symbols_fixture`. The test-first deps are
     `_TEST_FIRST_TOOL_LINK_DEPS` in the same file.
   - Also, `tools/licenses.json` says the walk is "deps() of every cc_binary
     that is not testonly," which the rule does not implement. The report quotes
     that comment without flagging the mismatch.
   - Correction: state the real walk scope and flag the stale comment in
     `tools/licenses.json:_comment`.

3. (c) "gloop's BUILD is byte-identical."
   - Found: only the `interval` and `os/core` target blocks are identical across
     the pins. The file as a whole is not, because `status` differs.
   - The table also omits that the final `status` adds
     `@abseil-cpp//absl/base:nullability` (`gloop/util/status/BUILD:199` in
     20261006.0).
   - Correction: "the `interval` and `os/core` target blocks are identical;
     `status` differs" and mention the added `nullability` dep.

4. (d) "the only repo hits are the queued plan step and the survey note."
   - Found (`git grep`): `tools/dedup/ir_sim.py` has
     `"-fno-exceptions", "-fno-rtti"` in `CLANG_FLAGS`, a clang invocation in a
     tool. Also `docs/plan/notes/handoff-2026-10-21.md` and
     `docs/plan/README.md`.
   - The claim that Bazel builds use neither flag still holds: no hits in
     `.bazelrc`, `user.bazelrc`, or any BUILD or `.bzl` file.
   - Correction: "no Bazel build sets either flag; `tools/dedup/ir_sim.py`
     uses `-fno-exceptions` in a non-Bazel clang call."
   - Update (2026-11-29): the first half no longer holds. `.bazelrc` sets
     `-fno-exceptions` for target and host C++ builds (row F471,
     dated 2026-11-03, open); `-funsigned-char` is still set nowhere.

5. **(d) omission: gloop's own `.bazelrc`.** The report says "nothing in gloop's
   BUILD files sets these flags." That is true for BUILD and `.bzl` files, but
   it omits gloop's root `.bazelrc`.
   - Found: `gloop/.bazelrc:9` is
     `build --copt=-fno-exceptions --host_copt=-fno-exceptions`.
     `gloop/.bazelrc:12` is
     `build --copt=-funsigned-char --host_copt=-funsigned-char`.
     `gloop/.bazelrc:2` sets `-std=c++20`.
   - Whether our build reads a dependency's `.bazelrc` is UNVERIFIED: Bazel's
     docs were not read in this pass.
   - Correction: cite `gloop/.bazelrc:9,12` and say the flags come from gloop's
     `.bazelrc`, which our build does not read (to be confirmed against the
     Bazel docs).

6. **(e) omission: the tcmalloc row.** The report cites
   `tools/repo_shape_libraries.txt` for protobuf but never mentions its row
   `module:tcmalloc`.
   - Found: `tools/repo_shape_libraries.txt` is
     `module:tcmalloc | tcmalloc | outside | declared by gloop; unverified...`.
     Gloop's `gloop/util/gtl/BUILD:682` (`unique_array`) and
     `gloop/thread/BUILD` depend on `@tcmalloc`.
   - Any allowlisted target whose closure reaches tcmalloc makes the `outside`
     row false. The `module:boringssl` and `module:jsoncpp` rows of
     tools/repo_shape_libraries.txt carry the same "unverified" status.
   - Correction: add this as an open point for the (e) analysis.

7. **(e) overclaim: `gtl:interval` "would link" abseil objects.**
   - Found: `gloop/util/gtl/BUILD:289-301` declares `interval` with
     `hdrs = ["interval.h"]`, so it is header-only. The closure is a superset of
     what a consumer links, and the actual link set depends on the symbols used.
   - Correction: "its closure contains compiled abseil targets (strings, cord,
     crc32c, str_format_internal, synchronization, time); which objects link
     depends on the symbols a consumer uses."

8. **(f) EINTR.** The rule list "timers, crashes, retries, raw syscalls, EINTR,
   paths" is cited to `docs/rules/index-code.md`.
   - Found: `docs/rules/index-code.md` has no EINTR rule. "EINTR" appears only
     in `docs/testing.md` and `docs/coverage.md`, and no rule
     file contains it. The "paths" rule sits at
     `docs/rules/style/no-paths-after-startup.md`, outside the cited range. The
     other items are the rules `no-timers`, `no-intentional-crashes`,
     `no-retry-loops` and `no-raw-syscalls`, listed in docs/rules/index-code.md.
   - Correction: drop EINTR from the rule list, or cite `docs/testing.md` as a
     test concern rather than a rule. Cite paths at
     `docs/rules/style/no-paths-after-startup.md`.
   - Update (2026-12-01): the finding that no rule file contains "EINTR" no
     longer holds. The rules `no-retry-loops` and `not-retry-loops` name it
     (docs/rules/style/no-retry-loops.md,
     docs/rules/style/not-retry-loops.md), and docs/rules/index-code.md links
     `not-retry-loops`. The finding that "EINTR" appears only in
     `docs/testing.md` and `docs/coverage.md` is withdrawn: it also appears in
     docs/design.md, docs/style.md and docs/rules/index-code.md. The
     correction to drop EINTR from the rule list is withdrawn: EINTR is now a
     named rule concern. The finding that `docs/rules/index-code.md` has no
     EINTR rule stands: its one mention is index text for the
     error-worse-than-miss rule, not an EINTR rule.

### Confirmed and supplementary notes

- **Confirmed (the report is right):** every `path:line` and quoted guard line
  in (d), including the final pin's lines (`:36`, `:40`, `:70`, `:87`, `:93`,
  `:101`, `:104`). `_LIBCPP_VERSION` is `220108` at
  `external/+llvm_distribution+dcfs_llvm/include/c++/v1/__config:33`, so the
  libc++ >= 21 claim holds. The 64 `default_visibility` declarations across 69
  BUILD files, the 484 of 487 headers with the guard (the three exceptions are
  `enforce_gloop_support.h`, `file_toc.h` and `examples/example/example.h`), and
  the zero gloop refs in dcfs, tools, bench, test and third_party build files.
- Confirmed interval dep list is identical across pins (`:289-301` vs
  `:301-313`). `syscalls` and `cpu_set` are identical too
  (`os/core/BUILD:26-35`, `:63-74`).
- `user.bazelrc` exists (14 lines, no `copt`). My earlier summary said it
  did not exist; that was wrong. The report's claim that it has no occurrence is
  correct.
- **Coder checklist, for this job:** there is no diff or commit. Questions 1-10
  and 12 are N/A (no code, test, comment, constant or commit was written). Q11
  `bazel test --config=fast //tools/...` was not run because the job forbids
  building with Bazel; the report says so. Q13 is yes: each finding above
  carries its path:line. Delegated: none.

### UNVERIFIED (not checked, or checked and not settled)

- The number of targets in the `gtl:interval` closure (no query run).
- Whether a dependency's `.bazelrc` is read by our build (Bazel docs not read
  here).
- Compiler behaviour: that `static_assert((char)-1 > 0)` fails under our
  toolchain today. Nothing was built.
- That `--per_file_copt=gloop[+]/@...` works. The repo uses the same syntax for
  `liburing` and `google_benchmark` only (`.bazelrc:google_benchmark`), so it is
  untested.
- The googleapis label and its licence (`gloop/util/status/BUILD:216`), and the
  grpc licence.
- The survey passages under `gloop-survey-2026-11-03.md:3-dependencies` and
  `:summary-table`, which I did not re-read in this pass.
