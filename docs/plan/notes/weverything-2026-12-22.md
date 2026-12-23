Written by: Claude (Dircachefs Mechanization's worker)

# -Weverything on our code: measurement, deny-list, first fixes (plan 7.3)

2026-12-22, russ asked to get step 7.3 started. Main at 643d98856. This
note measures; the flags are not turned on in `.bazelrc`.

## Result in one paragraph

With the compat family, `-Wpadded` and `-Wnullability-extension` off
(66771 warnings, 11 flags, all denied), `-Weverything` leaves **10105
distinct warnings in 47 flags** on our code: 2697 in tools/, 3369 in
test/qemu, 2522 in dcfs tests, 405 in dcfs/, 361 in dcfs/testonly, 298
in third_party overlay code, 57 in bench, 323 in the fixtures that are
meant to be wrong, 50 in generated headers, 23 in carried copies. Of
the 47: 28 are fix (4 of them the unsafe-buffer flags), 15 are proposed
deny (plus the 11 above, so 26 `-Wno-` in all), 2 occur only in the
fixtures, 2 are fixed by this branch (`shadow-field-in-constructor`,
`format-signedness`; `unused-parameter` and a few single sites are fixed
in part). Section "Deny-list" has the list. `-Wnullability-completeness` and
`-Wnullable-to-nonnull-conversion`: **0** warnings each (not one in the
whole build), so they cost nothing.

## How it was measured

One build from the lane (`bazel_gate.py bazel build`), the flags on the
command line, the scope of the `.bazelrc` `--per_file_copt`
(`.*,-external/.*,-\x40.*`), with `-Weverything,-Wno-error,-Wsign-compare`
(`-Wno-error` undoes the `.bazelrc` `-Werror`, `-Wsign-compare` the
`-Wno-sign-compare`), over 1026 cc_library, cc_binary and cc_test targets of
//dcfs/... //tools/... //bench/... //test/... //third_party/... with
`--keep_going` and `--output_groups=compilation_outputs`. Left out: the 17
targets tagged `llvm_static_analyzer` (//third_party/llvm,
//tools/fuse_extract: its sources are counted by none of the numbers below;
tools/fuse_extract is not to be touched anyway) and //third_party/llvm,
//third_party/libcxx_msan (LLVM from source). Not measured: the 140
`_guest_daemon` targets (they compile the same sources in another
configuration) and the one manual fixture, tools/warnings/testonly/throw.cc,
which is meant not to compile. Two builds: the first with everything on (to
count the compat family: 66771 in our files, 11 flags, table below), the
second with those flags off and the external-header fix below (the main
table).

The traps, and how they were handled:

- The lane's `agent` config hides INFO events, where a compile that
  succeeds reports its warnings. `--ui_event_filters=info,...` without a
  `+` hid errors too (rc=1, no output): `+info,+warning,+error,+debug`
  works. Bazel cuts an action's stderr at 10 MB unless
  `--experimental_ui_max_stdouterr_bytes=-1`. An action-cache hit does not
  replay warnings: a `-DMEAS=N` on the command line forces a recompile.
- A planted `int weverything_planted_global = 3;` in bench/dm_delay.cc
  appeared in the output (3 times, one per includer), so the output
  shows warnings. It was reverted.
- A header's warning appears once per includer: counted as distinct
  (path, line, column, flag): 88312 distinct in the first build, 10105 in
  the second. Counts below are of that key. Generated code (under
  bazel-out) and carried copies (`tools/carried_copies.txt`, status
  unmodified: only tools/fhtest.c) are separate columns, because they must
  not be edited.
- Output of the builds was checked for credentials: the matches of
  `x-buildbuddy|remote_header|api[-_ ]?key` are lines of our own source
  (tools/ci_*, history_gate.cc) printed as warning context, not
  credentials. Nothing was quoted from them.

## External headers (russ: "not a question for russ")

`-Weverything` in a file of ours also warns in the headers it includes: 20405
warnings in bench/ alone, nearly all in Abseil, and `-Werror` would fail
every file. 7.3 says external repositories are not built with these
warnings; the headers must be system headers for our files. Tried:

- `--system-header-prefix=external/`: no effect. clang matches the prefix
  against the include as spelled (`absl/base/config.h`), not against the
  directory the header was found in. `--system-header-prefix=absl/` (and
  gtest/, gmock/) works but needs one flag per repository, and a new
  repository is silent until it warns (simdjson, re2 and sqlite3 headers
  were 6749 of the 11434 left).
- `--features=external_include_paths`: **works, covers every
  repository**. It is Bazel's own feature; the toolchains_llvm toolchain
  honours it. Evidence: `//tools:ci_kernel_key` (includes simdjson and
  Abseil) had 291 warnings in external headers without it and 0 with it
  (3 left, all in tools/). The whole second build was with it and
  contains 0 warnings from `external/`. Proposal: the
  feature `external_include_paths` in `.bazelrc`, next to the flags.

Not covered by it: the kernel uapi `linux/fuse.h` copies (the
`//dcfs:linux_uapi_fuse` and `fuse_layout_header_*` targets,
`_virtual_includes`, 50 warnings) and generated protobuf headers
(`dcfs/testonly/status_wire.pb.h`): they are generated copies of code that
is not ours. They need `includes =`/`-isystem` in their cc_library
(proposed with 7.3's flags), not a source fix.

## The table

All counts are distinct warnings (path, line, column, flag) in the second
build. Columns: dcfs = dcfs/ non-test, tests = dcfs/*_test.cc and
fixtures of tests, testonly = dcfs/testonly/, fixtures = the files meant to
be wrong (tools/style_matchers/*, tools/warnings/testonly/), generated =
bazel-out, carried = tools/fhtest.c. "files" is distinct files over all
columns. Verdicts: FIX, DENY (with the reason below), FIXTURE, FIXED
here (part 2 of this branch).

- `-Wglobal-constructors`: 6150 in 386 files (dcfs/tests 1770, dcfs/testonly
  160, tools 1782, bench 4, test/qemu 2220, third_party 189, fixtures 25).
  DENY FOR TESTS ONLY: gtest TEST()/TEST_F()/TEST_P() expand to a global
  constructor (6076 of 6150 are in `*_test*.cc` files, 9 more in test guest
  mains). Outside tests the flag stays on: see the deny-list, item 4.
- `-Wunsafe-buffer-usage`: 1048 in 153 files (dcfs 29, dcfs/tests 44,
  dcfs/testonly 23, tools 531, bench 29, test/qemu 354, third_party 17,
  carried 21). FIX: russ 2026-12-22: move to std::span; see "Unsafe buffer
  usage".
- `-Wmissing-designated-field-initializers`: 849 in 168 files (dcfs 82,
  dcfs/tests 213, dcfs/testonly 77, tools 230, test/qemu 221, third_party 26).
  DENY (russ to confirm): a designated initializer that names only the fields
  a case sets (the rest take their default member initializers) is how our
  tests and events are written; fix is to list every field; 849 sites.
- `-Wdisabled-macro-expansion`: 313 in 77 files (dcfs 11, dcfs/tests 101,
  dcfs/testonly 22, tools 11, test/qemu 168). DENY: glibc defines
  RLIMIT_NOFILE, SOCK_STREAM, MS_BIND, IN_NONBLOCK, si_pid ... as
  self-referential macros (enum value and macro of one name); every use warns;
  cannot be satisfied.
- `-Wmissing-prototypes`: 307 in 76 files (dcfs 2, dcfs/tests 67,
  dcfs/testonly 6, tools 6, test/qemu 8, third_party 10, fixtures 208). FIX:
  static/anonymous namespace; the --wrap link fakes (__wrap_x) get an extern
  "C" prototype; fixtures are a group of their own.
- `-Wunused-parameter`: 219 in 9 files (dcfs 170, dcfs/tests 1, dcfs/testonly
  22, fixtures 26). FIX: /*name*/ in the parameter list (Google style allows
  commenting the name out).
- `-Wunsafe-buffer-usage-in-libc-call`: 218 in 74 files (dcfs 11, dcfs/tests
  71, dcfs/testonly 9, tools 2, bench 19, test/qemu 92, third_party 14). FIX:
  russ 2026-12-22; memcpy/strlen/strcmp on a pointer: use the span or
  string_view overload (absl::c_copy, std::ranges::copy, ==).
- `-Wreserved-identifier`: 192 in 31 files (dcfs 1, dcfs/tests 116,
  dcfs/testonly 14, tools 10, test/qemu 12, third_party 19, fixtures 4,
  generated 16). DENY: __wrap_open/__real_open are the names the linker gives
  --wrap fakes, __asan_default_options and protobuf/kernel headers: the same
  reason as clang-tidy bugprone-reserved-identifier in .clang-tidy.
- `-Wsign-conversion`: 159 in 68 files (dcfs 20, dcfs/tests 33, dcfs/testonly
  1, tools 34, test/qemu 64, third_party 6, fixtures 1). FIX: explicit
  static_cast or a checked conversion where the range is known; or a
  signed/unsigned type that matches (absl::bit_cast, SimpleAtoi result type).
- `-Wnrvo`: 98 in 56 files (dcfs 32, dcfs/tests 7, dcfs/testonly 5, tools 9,
  bench 1, test/qemu 38, third_party 5, fixtures 1). FIX (russ to see cost):
  98: return a local by name on every path, or build the result in place; a
  restructuring, not a cast.
- `-Wswitch-default`: 92 in 36 files (dcfs 5, dcfs/tests 44, dcfs/testonly 8,
  tools 1, test/qemu 32, third_party 2). DENY: Google style asks for default
  only for non-enum switches; on an enum, a default hides the compiler
  complaining about a case that was added (-Wswitch); contradicts our
  exhaustive switches.
- `-Wexit-time-destructors`: 71 in 40 files (dcfs 1, dcfs/tests 4, tools 23,
  bench 4, test/qemu 22, third_party 3, fixtures 14). FIX: absl::NoDestructor
  for function-local statics (Google style: no non-trivially destructible
  statics); none comes from a macro.
- `-Wunsafe-buffer-usage-in-container`: 57 in 29 files (dcfs 13, dcfs/tests
  13, dcfs/testonly 2, test/qemu 29). FIX: russ 2026-12-22; std::span<T>(ptr,
  n) of the kernel/libc edge, made in one small function.
- `-Wimplicit-void-ptr-cast`: 41 in 3 files (tools 21, test/qemu 20). DENY: in
  the C files (tools/*.c): C converts void* implicitly; the warning says the C
  is not C++.
- `-Wc2y-extensions`: 35 in 11 files (tools 12, test/qemu 12, third_party 6,
  fixtures 5). DENY: __COUNTER__ inside ABSL_FLAG and ABSL macros; cannot be
  satisfied.
- `-Wundefined-func-template`: 27 in 20 files (dcfs 5, dcfs/tests 12,
  dcfs/testonly 1, test/qemu 8, fixtures 1). FIX: explicit instantiation or
  define the template in the header (backing_syscalls.h fcntl<N>).
- `-Wshorten-64-to-32`: 26 in 10 files (dcfs 10, dcfs/tests 13, test/qemu 2,
  carried 1). FIX: checked narrowing (absl::StatusOr, or a static_cast after
  the range check).
- `-Wmissing-variable-declarations`: 25 in 9 files (fixtures 25). FIXTURE:
  only the deliberately wrong fixtures.
- `-Wweak-vtables`: 24 in 16 files (dcfs 7, dcfs/testonly 5, tools 3,
  test/qemu 9). FIX (cost): out-of-line destructor in the .cc of each
  interface class (24 classes).
- `-Wdocumentation-unknown-command`: 16 in 4 files (generated 16). DENY for
  generated: only the kernel uapi fuse.h copies; see Generated code.
- `-Wswitch-enum`: 14 in 10 files (dcfs 3, dcfs/testonly 4, tools 4, test/qemu
  3). DENY: absl::StatusCode carries
  kDoNotUseReservedForFutureExpansionUseDefaultInSwitchInstead_: Abseil says
  to use default; the warning wants every enumerator even with a default.
- `-Wc99-extensions`: 10 in 6 files (dcfs 1, dcfs/testonly 1, generated 8).
  DENY: flexible array member at the end of a kernel-shaped struct
  (dcfs/syscalls.h) and C99 compound literals in fixtures.
- `-Wcomma`: 10 in 2 files (test/qemu 10). FIX: test/qemu: two sites each
  comma operator; split.
- `-Wunreachable-code`: 10 in 4 files (dcfs/tests 1, test/qemu 9). FIX: remove
  the dead branch or mark the check.
- `-Wcast-qual`: 9 in 2 files (tools 2, test/qemu 7). FIX: const-correct the
  cast.
- `-Wthread-safety-negative`: 9 in 1 files (test/qemu 9). FIX: add the
  negative capability annotation (EXCLUSIVE_LOCKS_REQUIRED(!mu)).
- `-Wmissing-noreturn`: 8 in 5 files (test/qemu 2, fixtures 6). FIX:
  [[noreturn]]; the fixtures are meant wrong.
- `-Wshadow-field-in-constructor`: 7 in 1 files (tools 7). FIXED here: rename
  the parameter.
- `-Wunused-macros`: 6 in 2 files (fixtures 6). FIXTURE: fixtures only.
- `-Wshadow-uncaptured-local`: 6 in 3 files (dcfs/tests 3, test/qemu 3). FIX:
  rename.
- `-Wunreachable-code-return`: 6 in 2 files (dcfs/tests 3, test/qemu 3). FIX:
  remove or restructure.
- `-Wimplicit-int-conversion`: 5 in 5 files (dcfs/tests 1, dcfs/testonly 1,
  test/qemu 2, carried 1). FIX (1 fixed here): static_cast to the kernel field
  type.
- `-Wreserved-macro-identifier`: 5 in 5 files (fixtures 1, generated 4). DENY
  for fixtures/generated: fixture (a fortify.cc stand-in) and linux/fuse.h.
- `-Wshadow`: 5 in 4 files (dcfs/tests 1, test/qemu 3, third_party 1). FIX (1
  fixed here): rename.
- `-Wflexible-array-extensions`: 4 in 4 files (generated 4). DENY: kernel
  fuse.h (generated copy); same as c99-extensions.
- `-Wdeclaration-after-statement`: 4 in 2 files (tools 4). DENY: C files: C99
  mixing is the style we write.
- `-Wunused-member-function`: 4 in 3 files (dcfs/tests 3, test/qemu 1). FIX (1
  fixed here): remove it, or use it.
- `-Wrange-loop-bind-reference`: 3 in 1 files (tools 3). FIX:
  tools/history_gate.cc (not mine to touch): bind by value.
- `-Wcast-function-type-strict`: 3 in 2 files (dcfs 2, dcfs/tests 1). DENY (3
  sites): sqlite_files_at.cc: sqlite3_syscall_ptr is void(*)() and the API
  takes no other type; the Standard allows the round-trip cast.
- `-Wnested-anon-types`: 2 in 2 files (generated 2). DENY: kernel fuse.h only.
- `-Wdefault-const-init-var`: 2 in 1 files (test/qemu 2). FIX: test/qemu:
  initialise the const.
- `-Wimplicit-int-float-conversion`: 1 in 1 files (test/qemu 1). FIX:
  test/qemu: 1 site.
- `-Wctad-maybe-unsupported`: 1 in 1 files (test/qemu 1). FIX: test/qemu:
  spell the template arguments.
- `-Wsign-compare`: 1 in 1 files (test/qemu 1). FIX: test/qemu: 1 site; comes
  back on.
- `-Wfloat-equal`: 1 in 1 files (tools 1). FIX: tools/trace_validate.cc (not
  mine): compare with a tolerance or the bits.
- `-Wformat-signedness`: 1 in 1 files (tools 1). FIXED here: cast to the
  specified type.
- `-Wunsafe-buffer-usage-in-unique-ptr-array-access`: 1 in 1 files (test/qemu
  1). FIX: std::vector or span instead of unique_ptr<T[]>.

The flags already denied, from the first build (our files only, external
excluded): `-Wc++98-compat` 50094, `-Wc++98-compat-pedantic` 6265,
`-Wpre-c++20-compat-pedantic` 2715, `-Wpre-c++20-compat` 2289,
`-Wpre-c++17-compat` 2057, `-Wc++98-compat-local-type-template-args` 1482,
`-Wpadded` 1295, `-Wpre-c++14-compat` 306, `-Wnullability-extension` 225,
`-Wc++98-compat-bind-to-temporary-copy` 32,
`-Wc++98-compat-unnamed-type-template-args` 11: 66771 warnings.

## Deny-list (proposed, for `.bazelrc` with 7.3's flags)

Each line is `-Wno-...`, with its reason; none is denied for being a false
positive or for its cost.

1. `c++98-compat`, `c++98-compat-pedantic`,
   `c++98-compat-local-type-template-args`,
   `c++98-compat-bind-to-temporary-copy`,
   `c++98-compat-unnamed-type-template-args`, `pre-c++14-compat`,
   `pre-c++17-compat`, `pre-c++20-compat`, `pre-c++20-compat-pedantic`:
   we write C++23; these say that C++23 is not C++98 (the same for any
   `pre-c++23-compat`, not seen yet, and `c++98-c++11-...` forms: name
   them with the first).
2. `padded`: struct layout is the kernel's and libfuse's wire layout and
   a layout we chose; no rule of ours asks for padding to be explicit.
3. `nullability-extension`: `absl_nullable`/`absl_nonnull` are the
   annotations `docs/rules/style/pointer-nullability.md` requires (russ,
   2026-10-10); clang calls them an extension.
4. `global-constructors`, for tests only: gtest `TEST()`, `TEST_F()` and
   `TEST_P()` expand to a global constructor; cannot be satisfied. Google
   style forbids such objects in production code ("Static and global
   variables"), so the flag stays on there. Form: a `--per_file_copt` of the
   regex `.*_test[^/]*\.(cc|h)` with `-Wno-global-constructors`, plus the
   nine test guest mains that hold TEST() (test/qemu/guest/setid_diff.cc,
   tt_bound_guest.cc, sysrq_*_guest.cc). Outside tests 40 are left, in the
   non-test files that are not fixtures: 30 are `ABSL_FLAG` (Abseil's own
   idiom, which cannot be written without a global): the mains
   tools/gated_files_main.cc 3, graph_diff_main.cc 2, grows_main.cc 3,
   weakens_main.cc 3, third_party/linux/need_fragment_main.cc 6,
   test/qemu/uml_time_travel_host_main.cc 12, and
   tools/approved_settings_fixture.cc 1. They are named by the regex
   `.*_main\.cc` plus that one file, so a `--per_file_copt` by path works
   (include list `.*_main\.cc`, then `.*approved_settings_fixture\.cc`, with
   `-Wno-global-constructors`). The other 10 are real: bench/dcfs_bench.cc 4
   (config, targets, daemons, by-name table), tools/ci_kernel_key.cc 2 (two
   `const std::vector<std::string>` constants), dcfs/testonly/ own_filter.cc
   1 and wrapper_calls.cc 3 (a gtest Environment registered by a global, a
   shared page), test/qemu/guest/ setid_diff.cc 1 (its TEST() ones are
   counted above). Those are fixed, not denied.
5. `disabled-macro-expansion`: glibc defines `RLIMIT_NOFILE`,
   `SOCK_STREAM`, `MS_BIND`, `MNT_DETACH`, `IN_NONBLOCK`, `si_pid`... as
   macros of their own name; every use warns (313 sites).
6. `reserved-identifier`: the `--wrap` fakes (`__wrap_open`,
   `__real_open`) are named by the linker; `__asan_default_options` by
   the sanitizer; the same reason as `bugprone-reserved-identifier` in
   `.clang-tidy`. (Generated pb.h and fuse.h included.)
7. `switch-default` and `switch-enum`: on an enum, a `default:` hides the
   `-Wswitch` complaint for a case someone adds; Google style asks for
   `default` only when the switch is not on an enum. `switch-enum`
   wants every enumerator even with a default, and Abseil says to use
   `default` for `absl::StatusCode`, which carries a reserved
   enumerator.
8. `c2y-extensions`: `__COUNTER__` inside Abseil's macros.
9. `c99-extensions`, `flexible-array-extensions`, `nested-anon-types`:
   a flexible array member at the end of a kernel-shaped struct
   (dcfs/syscalls.h) and the kernel's own fuse.h; cannot be satisfied.
10. `implicit-void-ptr-cast`, `declaration-after-statement`: in the C
    files (tools/*.c); they say "this C is not C++" and "this C is not
    C89".
11. `cast-function-type-strict`: 3 sites, `sqlite3_syscall_ptr` is
    `void(*)()` and SQLite's API takes no other type.
12. `missing-designated-field-initializers`: russ to confirm. A designated
    initializer that names only what a case sets is how our events and
    tests are written; the rest take their default member initializers.
    The fix lists every field (849 sites, 6 areas).
13. `documentation-unknown-command`, `reserved-macro-identifier`: only in
    the kernel's fuse.h (generated copy) and a fixture; better handled by
    making those headers system headers, then not needed.

Not on the list, by ruling: `nullability-completeness` (0),
`nullable-to-nonnull-conversion` (0), `sign-compare` (1 site, test/qemu),
`unsafe-buffer-usage*` (russ, 2026-12-22: "Yes to moving that code to
things like std::span").

## Unsafe buffer usage

russ, 2026-12-22: "Yes to moving that code to things like std::span."
and "We shouldn't ship those bounds checks in the release binary."

1324 distinct warnings in four flags: `unsafe-buffer-usage` 1048,
`-in-libc-call` 218, `-in-container` 57, `-in-unique-ptr-array-access` 1.
By area (C++ unless stated): tools 54 (C: 479), test/qemu 288 (C: 188),
dcfs 53, dcfs tests 128, dcfs/testonly 34, bench 48, third_party 31;
carried tools/fhtest.c 21 (C, unmodified).
The kinds: array access `p[i]` 736, pointer arithmetic 304, libc call
(`memcpy` 151, fputs 8, memcmp 8, strcmp 7, memset 7, strtoull 7,
printf, fread, fwrite), two-argument `std::span(ptr, n)` 57,
unique_ptr<T[]> access 1.

What a fix looks like, by kind:

- Pointer plus length parameter: `std::span<const char>` or
  `std::string_view`.
- C array in a struct or local: `std::array<T, N>`; index with a span
  or a loop over the range.
- `argv`: dcfs/main.cc builds a vector of strings from `argv` three
  times (main, the fsck entry and one more); once at the entry:
  `absl::MakeSpan(argv, argc)` then `.subspan(1)`.
- Pointer arithmetic over a kernel buffer (fuse_wire.cc, backing.cc,
  session_loop.cc): `buffer.subspan(offset, n)`; `memcpy(out + k, ...)`
  becomes `std::ranges::copy` or `absl::c_copy` into
  `out.subspan(k)`.
- libc call: `memcpy(&value, rest_.data(), size)` has no span form that
  keeps the type: `absl::bit_cast` for a fixed size, `std::copy_n` of
  spans for a variable one. `strlen`/`strcmp` on a `char*`: string_view.

**C files cannot take std::span**: 479 in tools/*.c (tools/testutil.c 406,
tools/waitexit.c 57), 188 in test/qemu C, 21 in the unmodified carried
fhtest.c. russ ruled (2026-10-07, docs/plan/log.md) that tools/fhtest.c
and tools/testutil.c stay C. So: turn the unsafe-buffer flags off for C
sources only: a `--per_file_copt` of the regex `.*\.c$` (the `$` matters:
without it `.cc` matches) with `-Wno-unsafe-buffer-usage` and
`-Wno-unsafe-buffer-usage-in-libc-call`. Reason: C has no span.

**The raw-pointer edges.** A span has to be made from a pointer and a length
somewhere: the FUSE request read (`SessionLoop`, 4 sites), the `BackingPread`
family and getdents buffers (`backing.cc`, 4), SQLite callbacks, `argv`, the
kernel's `struct statx`/`dirent` buffers, and the guests' init programs. The
smallest form is a handful of tiny functions at the edge, e.g. a
`BufferOf` returning a span, wrapped in the `unsafe_buffer_usage`
begin/end pragma pair (clang 22), once per function, not one suppression
per use. That, or
`-Wno-unsafe-buffer-usage-in-container` (denying only the `span(ptr,n)`
constructor, 57 sites) is for russ to choose with examples; none is added
here.

**What the change buys.** The pinned libc++ has hardening mode NONE:
`include/x86_64-unknown-linux-gnu/c++/v1/__config_site` of the pinned
LLVM distribution defines `_LIBCPP_HARDENING_MODE_DEFAULT 2`, and
`__configuration/hardening.h` defines the NONE mode as
`(1 << 1)`, which is 2. Nothing in our build sets a mode, so
`std::span::operator[]` is unchecked today. russ, 2026-12-22: "We
shouldn't ship those bounds checks in the release binary." The release
stays unchecked: do not turn hardening on for it. Plan step 25.113
(russ, 2026-10-24) enables standard-library hardening in test builds
only. The two go together: this conversion gives every buffer a length,
and 25.113 makes the tests check it. 25.113 is not done here. In dcfs
code, no form that checks in every build: no `.at()`, `absl::Span::at`,
`gsl::at`, and no bounds-checked wrapper of our own.

Instruction cost at -O2 without hardening: a `std::span` passed by value
is two registers, as pointer plus length; `operator[]`, `subspan`,
`first`, `data`, `size` inline to the pointer arithmetic that was
there; `std::array` is the array; `string_view` likewise. `subspan(off, n)`
adds nothing without hardening (its precondition is an assert under
hardening only). `std::ranges::copy`/`absl::c_copy` of trivially
copyable spans lowers to `memmove`, as a memcpy does. A conversion that
adds instructions: a `std::vector` made from argv (once, at the
entry), and any place that re-slices in a loop and was a running pointer.
On the hot paths (FUSE request parsing in fuse_wire.cc and
fuse_request.cc, readdir filling in fuse_wire.cc) the risk is
small; dcfs's instruction-count test will measure it. Not measured here.

Batches, smallest risk first: (1) tools/ and bench/ C++ (54 + 48);
(2) third_party overlay C++ and dcfs/testonly (31 + 34); (3) dcfs tests
(128); (4) dcfs/ non-test (53: fuse_wire.cc, session_loop.cc, backing.cc,
main.cc) after the instruction-count baseline; (5) C files, after russ's
choice; (6) test/qemu (288 + 188 C) with its owner. The files named in the brief
hold 564 of the 1324.

## Real bugs, not fixed here

They need a failing test first and go to their owner.

1. dcfs/metadata_cache.cc, `DecodeAttr` and `ReadSubvolumeRow`
   (`-Wshorten-64-to-32`, six sites; the narrowing is with Product): a
   64-bit SQLite integer column is stored into `mode_t`, `uid_t` and
   `gid_t` (32-bit) with no range check. A value in the database above
   2^32 (a corrupt or hand-edited cache) comes back truncated and is used
   as a mode or owner. A test that stores a uid of 2^32 plus 1000 and
   reads it back would show it.
2. dcfs/backing.cc, `ReadFile` (`-Wsign-conversion`): `offset + total`
   (`off_t` plus `size_t`) as the `pread` offset: a negative `offset`
   would wrap. Whether a caller can pass one is for the owner to say; I
   did not find one.
## Files I may not touch (counts)

dcfs/dir_cache_fs_test.cc, dcfs/dir_cache_fs.cc, dcfs/backing_test.cc,
tools/trace_validate.*, tools/fuse_extract, dcfs/testonly/trace_recorder.*,
dcfs/testonly/instruction_pins*, tools/history_gate*, tools/ci_test_driver*
and test/qemu/**: they hold 316 of the non-unsafe fix warnings and 564 of
the unsafe-buffer ones (counts of the first listing; test/qemu is most
of both).

## Remaining work, in batches of about 40 files

Counts are files and warnings of the FIX flags other than unsafe-buffer, in
files I may touch, before this branch's fixes (the fixes of part 2 take
about 200 of the warnings, almost all in dcfs/protocol_events.h):

1. tools/ (33 files, 80 warnings): sign-conversion, exit-time-destructors,
   missing-prototypes, implicit conversions; one commit.
2. dcfs/ non-test (22 files, 224 warnings; 162 are the unused parameters of
   protocol_events.h, done): shorten-64-to-32 in metadata_cache.cc and
   backing.cc (with the real bug above: tests first), nrvo, weak-vtables,
   undefined-func-template.
3. dcfs tests (29 files, 80) with dcfs/testonly (14, 31): missing
   prototypes of the `__wrap_` fakes, sign-conversion, shorten.
4. third_party overlay (9, 25) and bench (2, 5): one commit with 3.
5. The unsafe-buffer batches above.
6. The files I may not touch and test/qemu: for their owners, with the
   counts in the table (316 + 564).
7. Fixtures: the files meant to be wrong keep their warnings; they need
   `-Wno-` per file (`copts` of the fixture target), not a fix.

## Batch 1 (tools/ and bench/): done, and the edges left

The commit "tools, bench: -Weverything fixes of batch 1" fixes, in 41 files
of tools/ and bench/ (not the files russ listed, not C files): 26
`exit-time-destructors` and the 6 `global-constructors` outside tests
(`absl::NoDestructor` in accessors), 14 `sign-conversion`, 4 of 5 `nrvo`,
2 `weak-vtables`, 6 `missing-prototypes`, and the unsafe-buffer warnings of
C++ code except the edges below. Re-measured with the flags on, those flags
count 0 in these files except the lines listed here. Left out and why:
`bench/dm_delay.cc` NRVO (one `return fd;` of a StatusOr beside returns of a
Status: only a second function would remove it).

The one change of behaviour: bench/dcfs_bench.cc read a flag or helper
argument that was not a number as the digits strtoull found, or 0; it now
says which flag and which text and exits 2 before anything is made or
mounted (tools/dcfs_bench_args_test.cc), and a delay that does not fit an
int is refused instead of cast.

The edges (no pragma added; russ chooses the form). Each is a place where
a kernel buffer, argv or envp gives a pointer without a length:

- argv, as `std::vector<std::string_view> args(argv, argv + argc);` (the
  warning is the pointer arithmetic): tools/buildbuddy_log_main.cc,
  ci_kernel_key_main.cc, shard.cc (`all`), stage_probe_test.cc,
  test_needs_fit.cc, trim_disk_cache_main.cc, unchanged_lines_main.cc.
  tools/noisy_verdicts_main.cc reads `argv[1]` twice and was left as it
  is (a changed line there would need a test of its usage branch).
- envp: tools/gated_files_main.cc, `for (; *envp != nullptr; ++envp)` in
  `Env`; `dcfs::ReadEnvironment` would remove it but fails differently.
- bench/dcfs_bench.cc: `argv[i]` in `ParseBenchFlags` and main (20 sites):
  `benchmark::Initialize(&argc, argv)` needs the `char **` and the removal
  of the flags this file owns rewrites it in place.
- The getdents64 record walk, a cast of `buf.data() + pos` to
  `linux_dirent64`: bench/dcfs_bench.cc (ForEachEntry),
  dcfs/testonly/files.h, tools/stage.cc, tools/trim_disk_cache.cc (the same
  loop four times; one helper in dcfs/testonly would make it one edge).
- bench/dm_delay.cc: the device-mapper ioctl buffer: the cast of
  `buf.data()` to `dm_ioctl`, `buf.data() + io->data_start`, `spec + 1`, and
  the span made over `io` to zero it in `Init`.

Diff coverage (`//tools/diff_coverage:check`, against the base of the
branch): none uncovered after listing in docs/coverage.md the changed
guest helper tools/testutil.c and two fixtures that no instrumented binary
runs. The history gate judges only C, C++ and headers of tools/
(`IsDiffCoverageFile` in tools/history_gate.cc: not tools/agents/ or
tools/kernel_bugs/), so bench/ needs no row there.

Next step, not in this batch: one helper for the getdents64 record walk
(the four copies above), in dcfs/testonly, then each caller loses its edge.

## Fixed by this branch (second commit)

`-Wshadow-field-in-constructor` (tools/weakens_test.cc, 7: now 0),
`-Wformat-signedness` (tools/testutil.c, 1: 0), `-Wunused-parameter` in
dcfs/protocol_events.h, dcfs/interrupts.h and three dcfs/testonly files
(176 of 219; the rest are in dcfs/dir_cache_fs.cc,
dcfs/testonly/trace_recorder.cc, dcfs/dir_cache_fs_test.cc and a fixture),
`-Wunused-member-function` in dcfs/sqlite_files_at_test.cc (1 of 4),
`-Wimplicit-int-conversion` in dcfs/metadata_cache_test.cc (1 of 5),
`-Wshadow` in third_party/debian/host_tools_test.cc (1 of 5). No behaviour
changes: names, parameter-name comments, a cast of a value that fits, one
unused accessor removed.

