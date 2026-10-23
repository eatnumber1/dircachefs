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
<a id="rule-google-is-law"></a>
**Google's rulings are law** (russ, 2026-10-19: "For future reference, the
Google style guide's rulings, when unambiguous and not overruled by our
local style guide, are law. The only time when judgement plays a role is
when the style guides are ambiguous, in which case obvious cases you can
disambiguate yourself, otherwise come to me."). An agent or reviewer does
not weigh a Google ruling against taste; only a rule here overrules it, and
where the guides are ambiguous a clear case is settled by the agent and any
other goes to russ.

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

<a id="rule-precedence-abseil-tips"></a>
## Precedence, and the Abseil Tips of the Week

When rules disagree, the first applies: (1) `AGENTS.md`, the `docs/rules`
indexes and every rule they link; (2) the Google C++ style guide (and Google's
other style guides, as above); (3) Abseil's Tips of the Week
(https://abseil.io/tips/) as design guidance. russ, 2026-10-09: "we adopt all of https://abseil.io/tips/. It's
a 'rule', but not as strong of a rule as the Google style guide or other
style rules I've established in the past. Coding and review agents should
use it as design guidance rather than firm rules."

- Coding and review agents use a tip when a design question matches one (the
  index page lists the titles; read the tip online). Nothing here vendors the
  tips.
- A review finding that rests on a tip cites its number (`TotW #NNN`) and is
  **advisory** unless it also breaks a rule above; the author may decline it
  with a reason.

## 1. C++

### 1.1 Enforced mechanically

- <a id="rule-formatting-enforced"></a>
  **Formatting is enforced, not requested, and it is Google's, with one
  kept deviation.** `.clang-format` is `BasedOnStyle: Google` plus
  `PointerAlignment: Right` (with `DerivePointerAlignment: false`, which it
  needs) and nothing else (russ, 2026-10-11: "When we do a codebase-wide
  reformat, I want Google's format rules to apply", then "keep the
  PointerAlignment: Right"); so pointers stay `int *p`. The pinned LLVM's
  clang-format runs behind `bazel run //tools:format` and a `small`
  `//tools:format_test` checks every tracked C/C++ file in `--dry-run
  -Werror` mode; buildifier for Bazel files and shfmt/shellcheck for shell
  (Google shell style) follow in 7.6b with their pins. The one-time
  reformat is one commit, listed in `.git-blame-ignore-revs`, made when no
  lane holds an unmerged code branch, since it touches most lines.
- <a id="rule-reformat-commit"></a>
  **A mechanical reformat commit** (clang-format, shfmt) may use the `style:`
  commit prefix (section 7) and is listed in `.git-blame-ignore-revs`
  (orchestrator ruling, 2026-10-18).
- <a id="rule-structural-style-checks"></a>
  **Structural style rules are checked by the pinned LLVM's own tools, in a
  test of tier `small`** (25.21): `//tools:style_checks_test` runs
  clang-tidy (`.clang-tidy`: the `google-`, `abseil-`, `bugprone-`, `cert-`,
  `concurrency-`, `misc-`, `modernize-`, `performance-`, `portability-` and
  `readability-` groups minus a deny-list in which every entry has a reason)
  and clang-query (one file per rule in `tools/style_matchers/`, each
  beginning with the style section it enforces, with a known-bad and a
  known-good fixture that `//tools:style_matchers_test` checks) over `dcfs/`,
  `bench/` and `tools/` with the build's own flags (`tools/style_checks.bzl`:
  Bazel actions, cached per file). So `bazel test --config=fast //tools/...`
  finds a violation in a diff with no one reading it. The findings that
  existed when a check was switched on are in `tools/style_checks_allow.txt`,
  keyed by file, function and check (never a line): a new finding fails, a
  fixed one must be taken off the list, and the list only shrinks.
  `status_uninitialized` and `pointer_without_nullability` are report-only
  (printed in the test log). Fix a finding in the code you touch; do not add
  a line for new code. The order is: fix the code so that it satisfies the
  check; where it cannot (the link-time fakes of `dcfs/testonly/` must have
  external linkage), a `NOLINT`, `NOLINTNEXTLINE` or `NOLINTBEGIN` naming
  the check in parentheses with the reason beside it, on the same line or in
  the comment directly above (russ, 2026-10-17: it is an apology for
  breaking the guide, and it stays at the site). A bare `NOLINT`, a wildcard
  and a check name with no reason fail `//tools:style_checks_test`. The
  allowlist is legacy backlog only: it shrinks and never gains a line. The edit
  loop's scoped run of the same checks is
  [`rule-quiet-output`](/docs/plan/process.md#rule-quiet-output).
- <a id="rule-authoritative-model"></a>
  **A tool or check works from the authoritative model of its input** (russ,
  2026-10-19: "If you want to come up with fewer rules that are more broad,
  that's ok too", after 25.58's macro scan matched text where clang had the
  answer): the compiler (AST matchers, clang-tidy checks and plugins,
  preprocessor callbacks) for C++, `bazel query`, `cquery` and aspects for
  the build graph, git plumbing for history, a real parser for each file
  format. Text matching over an input with such a model is allowed only where
  the model cannot answer, with the reason written beside the code. Signs of
  re-deriving the model: the tool carries its own parser of the language
  (header-guard detection, include parsing), or needs a meta-check to keep
  its input list complete.
- <a id="rule-include-what-you-use"></a>
  **Include what you use, enforced**: a target includes only headers of its
  direct deps (`layering_check`) and clang-tidy's `misc-include-cleaner`
  finds missing and unused includes, both with phase 7's clang toolchain
  (F6). Until then, state each direct dep in BUILD and add no include that
  nothing uses.
- **A POSIX macro that include-cleaner attributes to a C header is included
  from that header.** A macro such as `WIFEXITED`, `SIGKILL` or `SEEK_SET`
  gets `NOLINTNEXTLINE(modernize-deprecated-headers)` on its include, with the
  reason in the comment directly above it (orchestrator ruling, 2026-10-18).
- <a id="rule-no-uapi-copies"></a>
  **No copies of UAPI definitions.** The pinned sysroot's kernel headers
  (`<linux/fs.h>` and the rest of trixie's linux-libc-dev, step 7.1b) are
  the only source of a kernel constant, struct or ioctl number: no
  `#ifndef FS_IOC_...` shim, no local `struct` mirroring a UAPI one. A
  definition that is missing means the pin is too old: raise the pin, do
  not paste the definition (step 7.1d removed `dcfs/fsuuid_compat.h` and the
  `FS_CASEFOLD_FL` shim of `casefold_helper.c`). One shim remains: the
  `FS_IOC_SHUTDOWN` definition in `tools/testutil.c`, because the pinned
  sysroot's `<linux/fs.h>` (6.12) predates it; it goes when the pin is
  raised.
- <a id="rule-kernel-headers-match-test-kernel"></a>
  **Kernel headers match the tested kernel.** If our kernel headers are out of
  date, then we need to upgrade them. We should be using the kernel headers for
  the kernel version we test against. The toolchain sysroot's kernel UAPI
  headers are the tested kernel's: Debian trixie's linux-libc-dev 6.12, kept
  for the 6.12 test kernel by major.minor (russ, 2026-10-19: "Yes. Keep the
  Debian 6.12 headers."); a missing UAPI
  definition is fixed by upgrading the headers, never by pasting a constant.
  This strengthens rule-no-uapi-copies. One exception, granted by russ
  (2026-10-18): the `USER_NS_INIT_INO` definition in `dcfs/proc_status.cc`,
  written as an `#ifndef USER_NS_INIT_INO` block, because the 6.12 headers
  lack it and raising the minimum for one constant is not worth it.
- Include blocks are what clang-format's Google style produces: own header,
  C headers, C++ headers, then every other header in one sorted block
  (`"absl/..."`, `"dcfs/..."`, `"fuse_lowlevel.h"`).
- <a id="rule-warnings-are-errors"></a>
  Warnings: `-Werror`, `-Wimplicit-fallthrough`, `-Wno-sign-compare`
  today (`.bazelrc`); from phase 7 `-Weverything -Werror` with every
  disabled warning listed in `.bazelrc` with a reason. A suppression
  carries a comment saying why.
- <a id="rule-compile-time-logic"></a>
  **Move logic to compile time where you can** (russ, 2026-10-17): the
  type system, `constexpr`, `consteval`. An operation selector known at the
  call site (fcntl's `cmd`, an ioctl request) is a template argument; a
  runtime overload exists only where the value must come from a variable.
- <a id="rule-prefer-consteval"></a>
  **Prefer `consteval`, or `constexpr` where the function must also run at
  runtime, whenever feasible** (russ, 2026-10-19: "consteval (or constexpr)
  is preferred when feasible, as that moves bugs that must be tested for to
  being deterministically emitted at compile time."). A bug a test would
  have to catch is instead a compile error, every time. It enables
  `static_assert` tests of `constexpr` code and `consteval` constructors
  that reject a bad constant (the cases under
  [types over comments](#rule-types-over-comments)). Google's C++ guide
  says to "avoid complexifying function definitions to enable their use
  with `constexpr`"; this rule overrides that where the function can be
  made constant-evaluable without distorting the design: the same
  straightforward code, no contortions to satisfy the evaluator, no
  weakening of an interface. Where only a contortion would do, leave the
  function runtime and test it. Google's ban on using `constexpr` or
  `consteval` to force inlining stands. See also
  [move logic to compile time](#rule-compile-time-logic).
- <a id="rule-numbers-cite-their-source"></a>
  **Every bound, limit or size constant says where its value comes from**
  (russ, 2026-10-20: "Agreed"). The source is a kernel or man-page contract
  cited at its source, a measurement, or russ's ruling. "Headroom" is not a
  source. Reviewers ask where each number comes from. The history that
  prompted it: `ReadLinkAt` in `dcfs/backing.cc` grew a doubling loop capped
  at `PATH_MAX*4` (added in 1.2, 308dcb7a). Nothing cited that cap, and
  4.14's own commit message says a real kernel cannot reach it. Reading a
  symlink has no `PATH_MAX` cap in the kernel (`readlink_copy`,
  `fs/namei.c`); the filesystem bounds it. A number with no source is a
  defect, and a branch only a fake reaches is dead code until it cites its
  real cause.
- <a id="rule-mechanize-rules"></a>
  **Mechanize every rule you can** (russ, 2026-10-09, asked whether the three
  syscall-wrapper libraries `syscalls.h`, `syscalls_backing.h` (with a golden
  dependents test; since step 25.57 the door-guarded `backing_syscalls.h`)
  and `syscalls_process.h` were worth the extra headers
  (a fourth, `syscalls_flock.h`, since step 26.46):
  "Keep it. Mechanical invariant enforcement is more valuable."; russ,
  2026-10-17: "Remember to mechanize all of the style rules you can."). A
  rule that a Bazel target, a golden list, a clang-tidy check, a clang-query
  matcher or a gate with a known-bad self-check can enforce is enforced that
  way, not by a style sentence and a reviewer, even at the cost of extra
  structure; structure that exists to make an invariant mechanical (a split
  library, a golden list) is not merged away for simplicity. How to apply
  (orchestrator's reading, not russ's words): a rule proposed here comes with
  its check, or with a type that makes the wrong code not compile.

### 1.2 Narrowing Google's rules

- <a id="rule-std-optional-string-view"></a>
  **`std::string_view`, `std::optional`**, not the `absl::` aliases (none
  left in production code).
- <a id="rule-function-names"></a>
  **Function names**: every function is CamelCase (`SetXattr`), with the
  exceptions listed below. The first (russ, 2026-10-19: "Let's make the
  Syscalls interface use the man page naming convention."): the members
  of the one `Syscalls` interface, and so of `RealSyscalls` and the test
  fakes, are named for their
  libc and manpage name in lower case: `read`, `write`, `openat`,
  `fstatat`, `setxattr`, ... The thin layer over libc is those members.
  Each `RealSyscalls` member makes one libc call (`RealSyscalls::read`
  calls `::read`), with a typed signature, and nothing else. The
  door-guarded `backing::Read`, `backing::Openat` and the rest (step
  25.57) sit above the seam, are not thin, and so are ordinary CamelCase
  functions in `backing::`. The lower-case names again mark exactly the
  thin kernel boundary.
  - Enforcing the exception (step 25.58): clang-tidy's
    `readability-identifier-naming` cannot scope a lower-case exception to
    a namespace or class (`FunctionIgnoredRegexp` is global), so it checks
    no function names, and the clang-query matcher
    `tools/style_matchers/function_names.query` does: a function whose
    name starts with a lower-case letter or an underscore is reported
    unless it is in namespace `dcfs::syscalls` in one of
    `dcfs/syscalls{,_backing,_process,_flock}.{h,cc}`, a link-time fake the
    linker names (`__wrap_x`, `__real_x`), an `extern "C"` declaration
    without a body, an override, or an accessor. Lower-case accessors and
    mutators are permitted, as Google's guide allows (russ,
    2026-10-19: "Google's style guide stands. Lowerecase getters and
    setters are permitted."); the matcher recognizes them mechanically: a
    non-static member function with no parameter that does not return void (a
    getter, const or not; the shape is all it can see, so a non-void
    no-parameter method passes even if it is not an accessor),
    or one named `set_x` with exactly one parameter (a setter). Other
    lower-case methods, static ones and free functions are reported. Step
    25.41 moves the syscall exception to the members of `Syscalls` and its
    implementations. Classes, constants (`kName`), members (`name_`),
    namespaces and enumerators are checked by `readability-identifier-naming`
    (`.clang-tidy`). `clang-tidy` cannot tell class statics from struct
    statics, so a struct's static data member is also `name_` (Google's
    Struct Data Members says no underscore); none exist.
  - The typed signatures stay: a call looks like
    `ctx.syscalls().write(fd, buf)` with `buf` a
    `std::span<const std::byte>`, not `(fd, buf, n)`; names are
    `std::string_view`, not `char *`; errors come back as `Status` or
    `StatusOr` ([`rule-status-only-error-channel`](#rule-status-only-error-channel)).
    These are the libc deviations (the `char *` rule in section 1.2, step
    25.24; buffers as spans, step 25.37; typed signatures, step 25.38) and
    nothing here changes them (russ, 2026-10-18: "Be sure not to let that
    invalidate the other libc deviations we've already done (such as
    changing pointer+len to std::span, or changing char* to string_view).").
  - `ioctl` and `fcntl`: member templates cannot be virtual, so `Syscalls`
    has per-op virtual members named for the request in lower case
    (`ioctl_fs_ioc_getfsuuid`, `fcntl_getfl`; step 25.41 settles the exact
    form), each implemented by
    `RealSyscalls` with one libc call, and the typed `ioctl<OP>(...)` and
    `fcntl<OP>(...)` front ends are non-virtual templates that pick the
    member (russ, 2026-10-18: "Yes, ioctl and fcntl become free function
    templates."). Whether the front ends sit on `Syscalls` or are free
    templates taking a `Syscalls &` is settled by step 25.41.
  - The layering is `backing::ReadFile(ctx, ...)`, then
    `backing::Read(ctx, ...)` (the door check), then
    `ctx.syscalls().read(...)` (the seam), then `RealSyscalls::read`, then
    `::read`. The `Syscalls` interface is the only seam. `Context` carries
    it; daemon and backing code reach the kernel only through
    `ctx.syscalls()` (or a `Syscalls &` passed down). Tests elsewhere fake
    `Syscalls` (a `DelegatingSyscalls` base); `RealSyscalls`'s members are
    tested directly against the real kernel in the guest.
  - Enforcement, no exceptions (russ, 2026-10-19: "I don't like having
    FileDescriptor::close having an exemption (nor any other
    exceptions)"): only `RealSyscalls`'s library may include libc syscall
    headers or call libc syscall functions, and `banned_symbols` and
    [`rule-no-raw-syscalls`](#rule-no-raw-syscalls) are narrowed to that
    library.
  - Ownership is RAII at creation (russ, 2026-10-19: "No, RAII-at-create
    avoids leaks. I want other options.", then "Ok to Option 1."): every
    member that obtains a kernel resource returns an owning type bound to
    the `Syscalls` that made it, and `FileDescriptor`'s destructor closes
    through that `Syscalls`. `FileDescriptor`'s constructor is reachable
    only by `Syscalls` implementations, through a passkey; a fake
    constructs descriptors bound to itself and sees every close.
  - Each binary's `main` constructs one `RealSyscalls` and passes it
    down; there are no globals and no default instance.
  - Not yet true of the code: until step 25.41 lands, the code still has the
    old shape (lowercase `syscalls::` free functions, `-Wl,--wrap` fakes)
    under the door functions `backing::` (25.57), and that step moves it.
  - History: russ, 2026-10-19: "The root of the problem is that we've added
    too many features to what are supposed to be \"thin\" syscall
    wrappers."; on the layering, "I like your recommendation. Make it so",
    then "... but also I don't like having FileDescriptor::close having an
    exemption (nor any other exceptions)." That reversed the 2026-10-18
    rulings (free functions take `Context`; three interfaces), and the
    thin `syscalls::` free functions and `RawFd` it then recorded gave way
    to folding the thin layer into `RealSyscalls` ("Ok to Option 1."); see
    the 2026-10-19 entries in [the plan log](/docs/plan/log.md).
- **Every pointer says whether it may be null; a pointer that may not be
  null is usually a reference** (russ, 2026-10-10: "all pointers need
  either `absl_nullable` or `absl_nonnull`, including both raw pointers
  and smart pointers (e.g. `unique_ptr`). If you have a non-nullable
  pointer, prefer a reference instead."). `absl/base/nullability.h`
  (Abseil 20260817, pinned): the qualifier follows the pointer type,
  `Backing* absl_nonnull b`, `const char* absl_nullable name`,
  `std::unique_ptr<Connection> absl_nonnull db`,
  `absl::StatusOr<Foo* absl_nonnull>`. Order of preference for a
  parameter or member that is never null: a reference (`Backing &b`,
  `const Credentials &caller`); a pointer only where a reference cannot
  go (a member that is reseated, an optional-out parameter that is
  present, an owning `unique_ptr`), and then `absl_nonnull`. A pointer
  that may be null is `absl_nullable`, and the reader expects a null
  check before every dereference of it. For an optional, non-owning,
  read-only argument, `absl::optional_ref<const T>`
  (`absl/types/optional_ref.h`) is allowed and preferred over
  `const T* absl_nullable` (russ, 2026-10-10: "Allow it"): it cannot be
  dereferenced without a check and says "optional" in the type. (A
  `std::optional<T>` parameter copies; `optional_ref` does not.) A small
  trivially copyable T (two words or less) is passed as `std::optional<T>` by
  value; `absl::optional_ref<const T>` is for a larger or non-copyable T
  (Abseil TotW #234 spirit; orchestrator ruling, 2026-10-18, from the 22.5
  round 3 style review: `InterruptionPoint` is a 16-byte `string_view`
  wrapper).
  `absl_nullability_unknown` is
  not used: it is the annotation that says nobody decided. Mechanically:
  clang's `-Wnullability-completeness` and
  `-Wnullable-to-nonnull-conversion` as errors (7.3's `-Weverything`
  set: they stay off the deny-list), which refuse an unannotated pointer
  in any file that annotates one; `pointer_without_nullability.query`
  (25.21) reports a raw pointer or `unique_ptr`/`shared_ptr` parameter,
  field or return type without a qualifier, as a report-only count until
  plan step 25.16 annotates the tree and turns it into a gate (today 0
  annotations; the report counts them).
- **No `char *` for strings** (russ, 2026-10-11, on `openlog(const char
  *ident, ...)` in syscalls.h): "do not use `char*` to refer to strings.
  For owned strings, use std::string, for unowned strings, use
  std::string_view ... At all entry points to the program (such as `argv`
  in main), convert first from `char*` to an approved type, and at all
  exit points (such as `write`, in syscalls.h) convert back." Owned:
  `std::string`; unowned: `std::string_view` (in our C++20 build
  `absl::string_view` is an alias of it, so the `std::` spelling, as 1.2
  already says); several: `std::span<const std::string_view>` or a vector.
  Entry points convert at once: `main` turns `argv` into a
  `std::span<const std::string_view>` (or the vector of strings it
  already builds) before anything else reads it; a libfuse callback turns
  its `const char *name` into a `std::string_view` on its first line; a
  SQLite column read becomes a `string_view`/`string` in `sqlite.cc`.
  Exit points convert back, and a `string_view` is not NUL-terminated, so
  the conversion is a copy: `std::string(view).c_str()` (russ: "This
  should mostly happen (or exclusively) in syscalls.h"); the other exits
  are the SQLite C API in `sqlite.cc` and `fuse_reply_*` in
  `fuse_request.cc`/`fuse_ops.cc`. Nothing between an entry and an exit
  holds a `char *` to a string. (`char *` as a byte buffer handed to
  `read(2)` is not a string: a `FixedArray<char>`, 1.2.) Mechanically: a
  clang-query matcher `char_pointer_string` for `char *`/`const char *`
  parameters, returns, fields and locals; zero allowed outside the
  boundary files (`syscalls*.cc/.h`, `syscalls_process.*`, `sqlite.cc`,
  `fuse_ops.cc`, `fuse_request.cc`), whose own entries are allowlisted
  and only shrink (25.24; 67 sites outside syscalls today, 15 of them in
  fuse_ops.cc).
- <a id="rule-macros-discouraged"></a>
  **Macros are discouraged** (Google's guide says the same; russ, 2026-10-19:
  "maybe I spoke too strongly. I'm not looking to fully ban all propositions of
  a macro. Sometimes it's a significant improvement to have one (for example,
  ASSIGN_OR_RETURN and RETURN_IF_ERROR are significant readability
  improvements). But they're discouraged."). A new macro is justified only by a
  significant improvement and needs russ's approval, which also settles its
  name: the `DCFS_` prefix Google's guide asks for by default, or a name he
  chooses ("if I'm granting an exception I'll likely want to exercise control
  over the name it's given, so may choose to exempt the prefix rule too").
  Names that mirror Google-internal macros stay unprefixed (russ: "Unprefixed
  names are allowed if they mirror Google internal names. RET_CHECK (and
  friends like RET_CHECK_EQ), RETURN_IF_ERROR, ASSIGN_OR_RETURN, etc., all
  mirror Google internal names."; then "All the google-internal names you just
  listed are approved."). Header guards need no approval (russ: "Header guards
  are all approved. You'll need a general way to exempt them from needing to
  appear in the allowlist at all."), and `CONCAT` (dcfs/concat.h) stands on its
  own (russ: "preprocessor concatenation is useful for many macros (maybe we
  only have one, but it is generally useful). So maybe it should stand on its
  own and get an exemption? I'd actually exempt it from the DCFS_ rule too and
  just call it CONCAT"), and third-party macro names (FUSE_USE_VERSION, CHECK,
  LOG, ...) are exempt from the rule and the prefix (russ: "Third-party macros
  (such as FUSE_USE_VERSION, CHECK, LOG, etc.) are all exempt from the rule"):
  the list marks them `third_party` and names the library, and the check never
  fires on a macro defined in a third-party header. A helper used only to
  implement an approved macro may be approved by the orchestrator (russ:
  "Internal helpers are something you have my permission to approve on your own
  without asking me"); any other new macro needs russ. Approving an existing
  macro reviews it like a new one: its name must fit its current home and
  audience, and a generally useful macro stands on its own (as `CONCAT` does)
  rather than hiding in one user's header (russ, 2026-10-19: "Agreed"). The
  approved macros are `tools/approved_macros.txt`, one name per line with the
  date and who approved it, and it changes only by such a ruling (the merge
  gate `//tools:gated_files_tool` refuses a branch that changes it without his
  words, `rule-russ-gated-files` in `docs/plan/process.md`). The approval is
  enforced by a scan:
  `//tools:approved_macros_test` reads every C++ source of `dcfs/`, `bench/`,
  `test/qemu/` and `tools/` (not the matchers' deliberately bad fixtures) and
  fails on a macro that is neither on the list nor a header guard (`#ifndef N`
  then `#define N` with no body as the file's first directives, closed by the
  file's last `#endif`), and on a list entry nothing defines. `scan_covers_cxx`
  in `tools/repo_shape.py` keeps every package in the scan. That is the
  approval policy, one check; `cppcoreguidelines-macro-usage` is another and
  does not depend on it (russ: "I knew cppcoreguidelines-macro-usage only
  covers some kinds of macros. That one likely should go un-exempted, as it's
  calling out macros that can be implemented using other language features
  instead ... but also I want cppcoreguidelines-macro-usage in addition, with
  only obvious allowances (third-party macros, etc.), so likely a much smaller
  or zero-sized allowlist."). It reports a function-like, variadic or
  all-literal macro (not one with `#` or `##` in its body, nor a non-literal
  constant, nor an empty one), so a macro that `constexpr`, `consteval`, a
  function, a template or `std::source_location` can express is converted, not
  approved. Its `AllowedRegexp` holds only the names the list gives an
  allowance (a field naming why no other language feature can express the
  macro); a grant does not imply one. `CheckCapsOnly` is false, without which
  `AllowedRegexp` is not consulted at all. `readability-identifier-naming`
  wants the `DCFS_` prefix on every macro the list does not mark `exempt` or
  `third_party`. Both regexes in `.clang-tidy` are generated from the list by
  `bazel run //tools:approved_macros -- --write`, and the test fails if they
  disagree. A new macro needs russ's approval: report it instead of adding it
  to the list.
- <a id="rule-locals-non-const"></a>
  **Locals are non-const by default** (russ, 2026-10-11, on `const struct
  rlimit limit = *current;`): "no const on local scalars (unless needed).
  Our default is non-const. Sometimes const is needed or useful to code
  readers (for instance to improve thread-safety, or when creating a
  reference to someone else's pointer, etc.), but our _default_ is
  non-const." So a local value (`int n = ...`, `struct rlimit limit =
  ...`, `std::string path = ...`) is written without `const`; `const` on a
  local says something and the reader should find what: a reference or
  pointer to data owned elsewhere that must not be written through
  (`const Credentials &caller`, `const char *absl_nullable name`), a value
  shared between threads, a `constexpr` constant, or a value whose
  immutability a later line relies on (then say so). `misc-const-
  correctness` stays denied in `.clang-tidy` for the same reason: it
  wants the opposite default. Mechanically: a clang-query matcher
  `const_local_value` (a const-qualified local of non-reference,
  non-pointer type, excluding `constexpr`, `static`, parameters and
  the `gtest_` variables gtest's macros declare) under 25.21's
  aspect, with today's sites allowlisted and shrinking (25.20; 706
  sites in 270 allowlist lines when 25.45 switched it on, tests included).
- <a id="rule-flags-in-main-only"></a>
  **Flags are defined only in a program's main file** (TotW #103 "Flags Are
  Globals"; russ, 2026-10-11, on `IsDcfsFlagFile` claiming every file
  under `dcfs/`: "per https://abseil.io/tips/103 flags should only live in
  main.cc anyway. So this is overly broad."). `ABSL_FLAG` appears in
  `dcfs/main.cc` (and a tool's or bench's own main file), nowhere else;
  code reads configuration through parameters and structs built in
  `main`, never `absl::GetFlag` in a library. The usage-config predicate
  that tells Abseil's `--help` which files hold flags names exactly the
  main file, not a directory. Mechanically: `repo_shape.py` refuses
  `ABSL_FLAG(` and `absl::GetFlag(` outside files named `main.cc` (or the
  binary's own `<name>.cc`), no allowlist (25.20).
- <a id="rule-no-function-pointers"></a>
  **No function pointers or pointers to members for callables** (russ,
  2026-10-11, on `Scope`'s `void (ProtocolEvents::*begin)(...)` in
  protocol_events.h: "In general function pointers should not be used,
  absl::FunctionRef or absl::AnyInvocable are almost always the better
  choice."). A callable that is only called within the call it is passed
  to is an `absl::FunctionRef` parameter; one that is stored and called
  later is an `absl::AnyInvocable` (owning, move-only); a pointer to
  member bound to an object is `absl::bind_front(&T::f, &obj)` handed to
  one of those. `Scope` is the example: its `begin` is called once in the
  constructor (a `FunctionRef`), its `end` is kept for the destructor (an
  `AnyInvocable` member bound to the events object, which outlives the
  scope). The one tolerated exception, with its reason at the site: a
  table of captureless callbacks that must be copied by something that
  cannot move (the gtest parameter table in dir_cache_fs_test.cc, which
  `ValuesIn` copies, where `AnyInvocable` cannot go and a `FunctionRef`
  into a temporary table entry would dangle), which keeps a plain function
  pointer; this amends the 25.15 ruling that made that the general form
  for such tables. Mechanically: a clang-query matcher for function-pointer
  and member-pointer types in parameters, members and locals, with that
  one site allowlisted (25.20).
- **Banned: `std::function`, `std::unordered_map`/`std::unordered_set`,
  `std::chrono`** (russ, 2026-10-10: "These classes / functions are
  banned. Abseil's versions are always better."). In their place:
  `absl::AnyInvocable` (owning) or `absl::FunctionRef` (a parameter that
  is only called); `absl::flat_hash_map`/`flat_hash_set`
  (`node_hash_*` when pointers into the table must stay valid);
  `absl::Time`/`absl::Duration`/`absl::Now()` for time arithmetic (never
  for waiting: 1.11). Everywhere, tests included. Mechanically:
  `tools/style_matchers/banned_std.query` (25.21) reports every use of the
  three names in `dcfs/`, `bench/` and `tools/`; the sites that existed are
  in the shrinking `tools/style_checks_allow.txt`.
- <a id="rule-absl-time"></a>
  **Times are `absl::Time` and durations `absl::Duration` throughout** (russ,
  2026-10-17). A time arriving in a C struct (`statx`, `timespec`) is
  converted where it is pulled out of the struct. Provisional until 25.38
  confirms the conversion is lossless.
- <a id="rule-reach-for-abseil"></a>
  **Reach for Abseil before writing a helper**: `docs/abseil-utilities.md`
  (25.19) catalogues the pinned Abseil (20260817.0) with a swaps table
  (hand-written pattern → utility, each marked with the rule that demands
  it), a section per directory, the sites in our tree that still hand-roll
  one, and a ten-question reviewer checklist. Coders read the swaps table
  before writing string, container, function-object or status code;
  reviewers run the checklist on every diff.
- <a id="rule-absl-container-algorithms"></a>
  **Abseil's container algorithms, not iterator pairs** (russ, 2026-10-10,
  on `std::copy(in.begin(), in.end(), buf.begin())` in `backing.cc`:
  "There are helper functions in absl/algorithm/container.h that let you
  do e.g. `absl::c_copy(in, buf.begin());`. Use those instead of functions
  like std::copy."). `absl::c_copy`, `absl::c_sort`, `absl::c_find`,
  `absl::c_any_of`, `absl::c_count`, `absl::c_equal` and the rest of
  `absl/algorithm/container.h` (`@absl//absl/algorithm:container`) take
  the range; `std::copy(x.begin(), x.end(), ...)` says the same thing
  twice and lets the two ends disagree. A `std::` algorithm is written
  only where no `absl::c_` form exists (a sub-range on purpose, which the
  comment then names, or an algorithm Abseil does not wrap), and
  `std::begin`/`std::end` only to build such a sub-range. Applies to
  tests too. Mechanically: `tools/style_matchers/iterator_pair_algorithm.query`
  (25.21) reports a `std::` call whose first two arguments are `begin()` and
  `end()` (or `std::begin`/`std::end`) of one variable or member, in
  `dcfs/`, `bench/` and `tools/`; the sites that existed are in the
  shrinking `tools/style_checks_allow.txt`.
- <a id="rule-fixed-arrays"></a>
  **`absl::FixedArray`, not `std::vector`, for a buffer whose size is known
  when it is made** (russ, 2026-10-10). A `std::vector<T> v(n)` that is
  never pushed to or resized says the wrong thing: it advertises growth
  that never happens and pays for it (a heap allocation even for a few
  elements, a capacity field, the push_back surface). `absl::FixedArray<T>
  v(n)` says "n elements, decided once", keeps small arrays inline
  (`absl/container/fixed_array.h`; `@absl//absl/container:fixed_array`),
  and has no `push_back` to misuse. Rule of thumb: the size comes from a
  syscall's answer, a header field or a count argument, and the array is
  filled once and read: FixedArray. The size changes after construction,
  or the container is returned to a caller who expects a vector: vector
  (an `absl::InlinedVector` where the usual size is small and known).
  `std::string(n, '\0')` as a byte buffer handed to a syscall is the same
  smell when the result is not a string: a `FixedArray<char>` or
  `FixedArray<uint8_t>`. The example that set the rule: `GetGroups`
  (`backing.cc`, `std::vector<gid_t> groups(n)` for `getgroups(n, ...)`).
  Mechanically: a repo-shape check refuses `std::vector<T> name(expr);`
  in `dcfs/*.cc` and `dcfs/*.h` outside an allowlist that only shrinks
  (plan step 25.12).
- **ADL hooks** (`AbslStringify`, `AbslHashValue`, `operator<<`, `swap`)
  are hidden friends: defined inside the class they belong to, in that
  class's namespace, never in another namespace or file
  (`FileHandle::AbslHashValue`, `file_handle.h:33`).
- <a id="rule-composition-over-inheritance"></a>
  **Prefer composition over inheritance; inherit only from pure virtual
  interfaces** (russ, 2026-10-18). A fake or decorator implements the
  interface and holds what it wraps by reference, rather than deriving from
  a concrete class.
- **Test-only code** goes in `*_test.cc` or `dcfs/testonly/` (BUILD
  `default_testonly = 1`), never in a production file; production code has
  no test hooks.
- <a id="rule-module-layout"></a>
  **A module** is `foo.h` + `foo.cc` + `foo_test.cc` and BUILD targets
  `foo` and `foo_test`; header-only modules have a test only if they have
  logic. Unpaired by design: `main.cc`, `errno.cc` (the errno table behind
  `status.h`), `protocol_events_main.cc`. A module's header comment says
  what it is for and which layering rule it obeys (`dcfs/backing.h:27-52`).
- <a id="rule-ascii-only"></a>
  **ASCII only** in code and prose (one micro sign in `docs/design.md`); a
  comment's dash is ` -- ` (219 uses).
- <a id="rule-no-exceptions"></a>
  **No exceptions** (0 `throw`/`catch`); a status dropped on purpose is
  `.IgnoreError()` (15).
- <a id="rule-nodiscard"></a>
  **`[[nodiscard]]` goes on a function whose return type is not already
  must-use, and never on one that returns `Status` or `StatusOr`** (russ,
  2026-10-10, on `[[nodiscard]] absl::StatusOr<FsckArgs> ParseFsckArgs`:
  "StatusOr already is marked [[nodiscard]], so putting it on the return
  type of the method is redundant"). `absl::Status` and `StatusOr` carry
  `ABSL_MUST_USE_RESULT` on the type, so every function returning them is
  checked already; the attribute on such a function says nothing and is
  removed (25.17: 38 sites). It stays, and is expected, where the type
  itself is not must-use and dropping the value is a bug: an owned
  `FileDescriptor` (a leak or a lost error), a report struct the caller
  must act on (`CheckCacheDatabase`). Mechanically: `repo_shape.py`
  refuses `[[nodiscard]]` (and `ABSL_MUST_USE_RESULT`) immediately before
  `absl::Status` or `absl::StatusOr` in our C++ (25.17).
- **Integers**: `int64_t` row ids (`using InodeId = int64_t;`,
  `metadata_cache.h:56`), `uint64_t` node ids, generations and backing
  inode numbers, `size_t` sizes, `off_t` offsets, `int` for descriptors,
  flags and errnos.
- <a id="rule-ownership"></a>
  **Ownership**: an owned descriptor is a `FileDescriptor` (`dcfs/fd.h`), a
  borrowed one an `int fd` parameter; scope-exit work is `absl::Cleanup`
  (6 uses). In `dcfs/` only `syscalls.cc` calls `close()` by hand.
- `TODO(topic): ...` names what the work waits for (4 uses, all
  `TODO(coroutines)`).
- <a id="rule-readone-unique-lookups"></a>
  **`ReadOne` is for unique lookups only** (`metadata_cache.cc`): a primary
  or unique key, an aggregate, or `LIMIT 1`. It stops after the first row
  (no step to find the end: one statement step less per lookup, and
  `test/qemu/guest/syscall_budgets.txt` counts steps), so a second row would
  go unnoticed. A query that could return several and must check uses
  `ForEachRow` with `LIMIT 2` (`ParentOf`). There is no debug-only second
  step: it would restore the step the budgets count in the fastbuild; the
  checking build (26.2) is the place for one.

An optional, non-owning, read-only argument is `absl::optional_ref<const T>`,
not `const std::optional<T>&`, except that a small trivially copyable T (two
words or less) is passed as `std::optional<T>` by value (above; orchestrator
rulings, 2026-10-18).

<a id="rule-flat-namespaces"></a>
### 1.3 Namespaces

All code is in `namespace dcfs`, flat: no nested namespaces, with two
exceptions, `dcfs::syscalls` (its wrappers keep their libc names and so need
the qualifier) and `dcfs::sqlite3` (the SQLite wrapper layer). Call them as
`syscalls::open(...)` and `sqlite3::Connection`, never
`dcfs::syscalls::open` or `dcfs::sqlite3::Connection` and never with a
`using`. The other sub-namespaces (`cache`, `backing`, `testonly`, `events`,
`internal`) go: name things so that a flat `dcfs::` stays unambiguous (N1,
N2, N3, N5, N6). `backing` folds into `dcfs` as free functions (russ,
2026-10-07: no exception); only the three names that exist in both `cache`
and `backing` (`ParentOf`, `SetXattr`, `RemoveXattr`) get distinguishing
names (e.g. `BackingSetXattr`). A wrapper class is allowed only if the
clashes turn out to be more than those three and renaming reads worse.

<a id="rule-unqualified-dcfs-names"></a>
**Inside `namespace dcfs`, names of `dcfs` are not qualified** (russ,
2026-10-10, on `dcfs::DcfsErrnoToStatus(...)` in `backing.cc`: "We're
already inside the dcfs namespace, so unless ambiguous, you should not
name it"). `ErrnoToStatus(errno, "...")`, not `dcfs::ErrnoToStatus(...)`.
The two exceptions: a macro body, which expands anywhere and so qualifies
fully (`::dcfs::ErrnoToStatus`, as `status_macros.h` does), and a real
ambiguity, which is named in a comment at the call. Unqualified lookup
inside `dcfs` finds `dcfs::ErrnoToStatus` before `absl::ErrnoToStatus`
regardless, so the qualifier never did anything there. Mechanically:
`tools/style_matchers/dcfs_qualified_inside_dcfs.query` (25.21) finds a
`dcfs::` qualifier with no leading `::` inside `namespace dcfs` in `dcfs/`,
`bench/` and `tools/`, from the AST (it replaced the regex of
`tools/repo_shape.py`, which guessed the namespace from brace depth; today
0 sites).

<a id="rule-name-never-repeats-namespace"></a>
**A name says what distinguishes the thing from its siblings, and never
repeats the namespace.** The function now called `ProducedErrnoToStatus`
was `DcfsErrnoToStatus` until 25.14. It exists beside `ErrnoToStatus`
because the two differ in origin: `ErrnoToStatus` forwards a syscall's
answer, the other builds an errno dcfs itself chose (25.3). "Dcfs" named
neither; inside `namespace dcfs` it was the namespace said twice. The
distinguishing word goes in the name: `ProducedErrnoToStatus` beside
`ErrnoToStatus` (matching the predicate `ProducedByDcfs`, where "Dcfs"
is the contrast with the backing filesystem, not a prefix). Rule: an
identifier in `dcfs/` production code does not begin with `Dcfs`; a
project-name word elsewhere in a name is allowed only as a contrast with
something that is not dcfs (`ProducedByDcfs`, the `fuse.dcfs` mount type)
and the comment says what it contrasts with. Mechanically: `repo_shape.py`
refuses identifiers matching `^Dcfs[A-Z]` in `dcfs/*.h` and `dcfs/*.cc`
(25.14; the two names it was written against, `DcfsErrnoToStatus` and
`DcfsMountDevice`, are renamed).

<a id="rule-enum-class"></a>
### 1.4 Enums

`enum class`, nested inside the type it belongs to when it belongs to one
(`struct LookupResult { enum class Kind { kFound, ... }; Kind kind; };`),
converted when touched. The four nested unscoped `enum Kind`s were
converted in step 25.1. A scoped enum has no `operator<<`, so
`RET_CHECK_EQ/NE` print its underlying value (`RetCheckStreamable`).

<a id="rule-types-over-comments"></a>
Express invariants in the type system, not in comments. A field meaningful
only for some kinds or states is modelled with types (a distinct kind, or
a separate type per state that carries only its own fields, such as a
result type returned only on that path), so the compiler stops a read
where it means nothing; a comment like "For kX: ..." is not enough.
russ, 2026-10-17: "It's easy to ignore a comment. The compiler enforces
types. Express it in the type system."

A value that may be absent is a `std::optional` (for a string,
`std::optional<std::string_view>`), not a value that is empty or null by
convention: the type says it may be missing, and every reader must check
it. Ruling from the 22.5 style review, made by the orchestrator under
russ's "Express it in the type system" above.

Absence and emptiness are different states. Use `std::optional<T>` for a
value that may be absent only when `T` has no empty or default value that
could be mistaken for absence. Otherwise make the empty value
unrepresentable (a strong type whose constructor rejects it, `consteval`
for literals) or split the function, so each state the type allows is one
the code means. If empty is itself a meaningful value distinct from
absent, say what it means at the declaration.

No in-band sentinels. A value that may be absent is `std::optional<T>`,
and `T` cannot represent the sentinel: a strong type whose constructor
rejects it (a node ID rejects 0, which FUSE reserves; a pid type has no
0). Values from outside (kernel, database) enter through a factory
returning `absl::StatusOr<T>`; constants through a `consteval`
constructor. A type may hold a sentinel internally for storage (a
moved-from file descriptor's -1) only if no caller can observe or
compare against it. Convert syscall-boundary sentinels (-1, 0, pid 0)
into types immediately. Evidence: the `DcfsMount` `pid_ = 0` bug
(`kill(0, SIGKILL)`) found by the 25.34 review. russ, 2026-10-17: "I agree
with your style language" (the numeric part: "Yes").

<a id="rule-syscall-wrappers"></a>
### 1.5 `syscalls.h`

One thin wrapper per documented Linux syscall or libc call, named for its
manpage in lower case (`man 2 openat`, `man 3 ...`; `syscalls::setxattr`; the
door-guarded twin of a wrapper that reaches the backing filesystem is the
CamelCase `backing::Setxattr` of `backing_syscalls.h`, 1.6b),
returning `absl::Status` or `StatusOr` through `dcfs::ErrnoToStatus`. One
call, no composition (no retry loops, no decoding into containers, no
policy). **The wrapper's return type is the one place that records
whether a call can fail** (russ, 2026-10-10: "for the most part all
syscalls will return a Status indicating failure (that's _why_ we have
syscalls.h)"): a wrapper returns `Status`/`StatusOr` unless the manpage
says the call cannot fail, in which case it returns the value or nothing
(`umask`), and the special cases where failure comes back inside the
result (a struct with a per-item error, a partial count, or `setfsuid`'s
silent refusal that only a read-back with the -1 sentinel detects, which
the wrapper does and returns as a `Status`, 25.15) are decoded by the
wrapper into a `Status`/`StatusOr` or documented at the wrapper. Callers never need to know which
is which: `Status` is `[[nodiscard]]`, so a call that can fail cannot be
dropped, and a bare call compiles only for one that cannot (1.6a). Anything else is a helper in `backing.cc` built on the door-guarded
functions: the `/proc/self/fd/N` trick is a backing helper calling
`backing::Getxattr(path, ...)`. A wrapper that is thin but has a
non-manpage name is renamed to its manpage name, with a comment on any
per-thread raw-syscall detail (`setgroups_thread` becomes `setgroups`).
Nothing that is not a wrapper lives in `dcfs::syscalls`, so no ADL hook can
be found through it: checked by grep, the only template there is `ioctl`,
and `LogOpenFlags`/`AbslStringify` live in `dcfs/log_open_flags.h` as a
hidden friend at `dcfs` scope. Two documented irregulars: `dup` is
`fcntl(fd, F_DUPFD_CLOEXEC, 0)` under the name of the manpage's `dup(2)`,
and `linux_dirent64` is a type (glibc has no `struct linux_dirent64`; the
layout is from `man 2 getdents`), not a wrapper. The process-control wrappers
(`fork`, `execv`, `waitpid`, `kill`, `dup2`, `_exit`) are in
`dcfs/syscalls_process.h`, a separate library for `bench/` and the
`mount.dcfs` wrapper's daemon fork, the umount helper and fsck.dcfs,
the only one `tools/banned_symbols.txt` lets reference `execv`. `flock` is
alone in `dcfs/syscalls_flock.h` (step 26.46). Why four libraries (25.57):
`backing_syscalls.h` is its own target, the door-guarded `backing::`
functions, so that `//tools:backing_syscalls_users_test`'s golden list
enforces, in the build graph, that every backing-reaching syscall is made in
`backing.cc` and its lower layers, which keeps the fault sweep and the trace
recorder complete, since both hook `backing.cc`; `syscalls.h` is the thin
layer, in which the calls that take a backing fd, file handle or name are
reached only through their `backing::` twins (the `thin_syscall_twin` check,
1.6b);
`syscalls_process.h` exists so that `bench/` and the tools get wrappers
without dcfs's libraries; and `syscalls_flock.h` is its own target so that
`//tools:flock_users_test`'s golden list keeps every flock in production
code to `//dcfs:instance_lock` and the umount helper's lock files (1.8).

<a id="rule-pidfds-over-pids"></a>
**Prefer pidfds over plain pids** (russ, 2026-10-18). A child or daemon is
held as an owned pidfd (a `FileDescriptor`, from `clone3` with
`CLONE_PIDFD` or `pidfd_open`), signalled with `pidfd_send_signal`, and
waited on with `waitid(P_PIDFD)` or `poll`. A `pid_t` is only for printing
or for an API that takes nothing else. A pidfd names one process for its
lifetime (no pid-reuse race), has no in-band `0` or `-1` meaning "all" or
"none" (the `kill(0, SIGKILL)` bug), and is an event to wait on (no timers,
1.11). There are three sources: `clone3(CLONE_PIDFD)`, `pidfd_open(2)`, and
`open("/proc/<pid>", O_RDONLY|O_DIRECTORY)`, which `pidfd_send_signal(2)`
names with the other two. Only `clone3` has no window: each other source
learns the pid first and opens it after, and the pid can be reused in
between. The uses differ. Checked against the Linux 7.3-rc7 source
(`~/Sources/linux`; older kernels are not checked): `pidfd_send_signal`
accepts a `/proc/<pid>` fd (`kernel/signal.c:4074`, which falls back to
`tgid_pidfd_to_pid` at `fs/proc/base.c:3408`), but `waitid(P_PIDFD)`
(`kernel/exit.c:1786`) and `poll` need a pidfs fd, because `pidfd_get_pid`
(`kernel/pid.c:594`) and `pidfd_pid` (`fs/pidfs.c:725`) return `-EBADF` for
any other file. A proc directory has no `poll` operation, and a file with
none reports ready at once (`include/linux/poll.h:80`). So a `/proc/<pid>`
fd is for signalling only: wait on a `clone3` or `pidfd_open` fd.

<a id="rule-no-raw-syscalls"></a>
**No raw syscalls anywhere** (russ, 2026-10-07: a firm rule). Syscalls go
through `dcfs/syscalls.h` (and, for the backing filesystem, its door-guarded
twins in `dcfs/backing_syscalls.h`), where the failure is handled and
converted into a `Status`: no call of a libc syscall wrapper
outside `dcfs/syscalls.cc`, `dcfs/syscalls_process.cc` and
`dcfs/syscalls_flock.cc` (after step 25.41,
outside `RealSyscalls`'s library, with no exceptions), in production code,
tests, `dcfs/testonly/`, `bench/`, any C++ in `tools/` and any C++ under
`test/qemu/` (orchestrator ruling, 2026-10-18, from the 17.6 style review);
and no `std::filesystem` or file stream (`std::ifstream`, `std::ofstream`,
`std::fstream`), which open and walk files behind the wrappers
(`dcfs/testonly/files.h` has `ReadFileToString`, `ListDirectory`, `ListTree`,
`RemoveAll` and `FileSize` over them). A test calls the `backing::`
functions for a backing file or name, the `syscalls::` wrappers for the rest
(a thin function that has a `backing::` twin is refused there too, 1.6b), and
checks them with `ASSERT_OK`/`ASSERT_OK_AND_ASSIGN`, or
`.IgnoreError()` where failure is irrelevant; a missing wrapper is added to
`syscalls.h`, not worked around.
The `-Wl,--wrap` fakes of a `*_test.cc` define `__wrap_name` and call
`__real_name`, which are not calls of the libc name. Two exceptions, not
scanned: `tools/fhtest.c` is a copy of fuse-generation-qemu's
`guest/fhtest.c` kept in sync by hand (third-party code, never restyled) and
`tools/testutil.c` is a C program for the guest, kept in C alongside it;
neither can use the C++ wrappers; and `tools/banned_symbols_fixture.cc`
makes banned calls on purpose. `//tools:raw_syscalls_test` enforces the rule
over `dcfs/`, `dcfs/testonly/`, `bench/` and `test/qemu/` (`test/qemu/`
from 25.34;
names in
`tools/raw_syscalls_names.txt`). It cannot catch a call through a macro or
function pointer, a name not in the list, a stream or filesystem type named
without `std::`, a raw string literal containing a quote, or a local
function that shares a name (a false positive: rename it); `remove` is not a
listed name, because it would flag the `std::remove` algorithm (the file
calls are `unlink` and `unlinkat`).

A helper that composes wrappers (a command runner, for example) is CamelCase
and lives in `dcfs/testonly/` when only tests use it, never in `dcfs::syscalls`
(orchestrator ruling, 2026-10-18).

### 1.6 Errors

<a id="rule-error-handling-one-page"></a>
**Error handling on one page** (distilled 2026-10-11 from the week's rulings;
each line points at the rule that carries it):
1. A `Status` is a message to the caller, who may inspect it and decide; that
   is its purpose. So anything the caller must not be able to override is
   not conveyed as a `Status`: the subsystem whose state is poisoned records
   it, begins the orderly shutdown and refuses at its own door (1.6b). Status
   for the recoverable, state for the irrecoverable; never a crash.
2. A failure is handled where it is found, and its message is written
   there; the next thing starts after a blank line (1.6a). Undo is an
   `absl::Cleanup` beside the thing it undoes, cancelled at the commit point.
3. Two failures are never joined: return the first; the second is reported
   only when the first succeeded (1.6a, ruling 4).
4. No code handles a failure that cannot happen (1.10a). A failure that a
   configuration we may adopt makes possible is handled once, by the wrapper
   that owns the knowledge, which then returns a `Status` (1.5: `setfsuid`).
5. The errno a client sees is the backing's contract (1.12): dcfs forwards
   what the backing answered (`ErrnoToStatus`, logged at no level) and marks
   what it decided itself (`ProducedErrnoToStatus`, logged at ERROR); it
   never invents an errno for its own convenience, and atomicity promised by
   the syscall is kept however many internal retries that costs.
6. Every error path is tested as a happy path is (`AGENTS.md`, coverage;
   the `-Wl,--wrap` fakes), and a test asserts only what is under test:
   infrastructure failures in a test crash it (`CHECK_OK`), they are not
   test failures (1.6b). `CHECK_OK` for setup is a rule of thumb, not a
   firm ruling (russ, 2026-10-17: "I'll agree with the reviewer that it's a
   matter of taste. My rule about CHECK_OK for infrastructure was meant to
   be a rule-of-thumb rather than a firm ruling."): `ASSERT_THAT(...,
   IsOk())` on a setup line is also fine, reviewers flag neither, and
   nothing is converted for it.
7. The wrapper's signature says whether a call can fail (1.5): a `Status`
   return that the compiler will not let anyone drop, or no `Status` at all.

**Decision, no `Backing` class (the orchestrator, 2026-10-11, at russ's
request).** The backing layer stays free functions over `Context &` (the
2026-10-07 ruling that `backing` folds into `dcfs`). Reasons: the
poisoning needs one flag at the one door that already exists
(`backing_syscalls`, enforced by the build graph), not an object to carry
it; the testing seams exist (the `-Wl,--wrap` fault fakes and the
`ProtocolEvents` observer), and a virtual `Backing` would be a second
mechanism for the same thing; and the hot path gains nothing from
dispatch through an instance. Revisit when coroutines put per-request
state into the backing layer, or when a second backing kind (a network
filesystem reached differently) needs a different implementation behind
the same calls: those are the conditions under which an injected object
earns its place.

<a id="rule-status-only-error-channel"></a>
**`absl::Status`/`StatusOr<T>` are the only error channel**: no error
codes, no `errno` outside the syscall wrappers. `std::optional<T>` means
"absent is normal"; `StatusOr<std::optional<T>>` when it can also fail.

A function returning an owned descriptor carries `[[nodiscard]]`; one
returning `Status` or `StatusOr` does not, the type already is (1.2).

<a id="rule-propagate-with-macros"></a>
**Propagate with Abseil's macros, by their short names** (russ,
2026-10-10): `RETURN_IF_ERROR` and `ASSIGN_OR_RETURN`, which
`absl/status/status_macros.h` defines as aliases of `ABSL_RETURN_IF_ERROR`
and `ABSL_ASSIGN_OR_RETURN` when `ABSL_DEFINE_UNQUALIFIED_STATUS_MACROS`
is set; `//dcfs:status` sets it as a Bazel `defines` so every dependent
gets it, and `dcfs/status.h` fails the build if it is missing (25.15).
Never the `ABSL_` form (25.17 swept the 835 uses on 2026-10-10; the
repo-shape rule `absl_prefixed_status_macros` keeps them out). The tree defines no propagation macros. Its
own macros are `RET_CHECK`, `RET_CHECK_EQ/NE/GT/OK` (`dcfs/ret_check.h`, 68
uses): they return a `kInternal` `StatusBuilder` and take `<<` context. Use
`RET_CHECK` where a `Status` can be returned. Where it cannot (a libfuse
callback, startup), a crash is still not the answer: the no-intentional-
crashes rule applies (1.6b; `CHECK`, `LOG(FATAL)`, `abort`
are out of production code, each needs russ's case-by-case approval). A
value its source guarantees gets no check at all (1.10a): `fuse_ops.cc`
dereferences the `fuse_file_info` and userdata libfuse hands it, with a
comment saying where each comes from (25.9 had turned its 23
`CHECK_NE(ptr, nullptr)` into unreachable `RET_CHECK`s; 25.9b deleted
them). A failure a callback cannot return is handled in place, once:
`FuseRequest::ReplyNone` (FORGET has no reply to carry an error) refuses a
second reply and logs it. Never `assert`.

<a id="rule-statusbuilder"></a>
**Build a status one of three ways (russ: StatusBuilder, not `StrCat`).**

1. A failed syscall or libc call: `dcfs::ErrnoToStatus(errno, what)`,
   immediately after the call, never `absl::ErrnoToStatus`: only the dcfs
   wrapper attaches the `kErrnoTypeUrl` payload that `GetErrnoFromStatus`
   and `StatusToErrno` read (`status.h:15-19`). An error the kernel should
   see as a given errno is built the same way (`ErrnoToStatus(ENOTDIR,
   "the source is not a directory")`, `backing.cc:462`).
2. Any other new error: a builder helper from `dcfs/status.h`. Abseil has no
   `absl::InternalErrorBuilder` and the like, so `dcfs/status.h` provides
   `InternalErrorBuilder()`, `FailedPreconditionErrorBuilder()`,
   `NotFoundErrorBuilder()`, `InvalidArgumentErrorBuilder()`,
   `AbortedErrorBuilder()`, `UnimplementedErrorBuilder()`,
   `AlreadyExistsErrorBuilder()` and `ResourceExhaustedErrorBuilder()`, each
   returning `absl::StatusBuilder(absl::StatusCode::kX, loc)` with `loc` a
   defaulted `absl::SourceLocation::current()` parameter, so the status
   records the caller's line:

   ```
   return InternalErrorBuilder()
          << "fuse_session_mount(" << mountpoint << ") failed";
   ```

   Not `absl::InternalError(absl::StrCat(...))` or any `absl::XError(...)`
   in production code. A code with no helper uses
   `absl::StatusBuilder(absl::StatusCode::kX)` directly.
3. Context on a status from elsewhere: `absl::StatusBuilder(status) <<
   "..."` or `RETURN_IF_ERROR(expr) << "..."` (tested,
   `status_test.cc`; used in `main.cc` and `device_id.cc`).

**StatusBuilder keeps the errno payload.** Verified three ways. The header:
`StatusBuilder(const Status &)` wraps the original status and `SetPayload`
only adds (`status_builder.h:162-175`, `:290-297`). The source: the built
result is made by `StatusRep::Clone(message, include_payloads=true, ...)`
(`status_builder.cc` `SetMessage`; `internal/status_internal.cc:216`). The
tests: `ErrnoPayloadTest.SurvivesStatusBuilderAnnotation` and
`...SurvivesAbslReturnIfErrorAnnotation` (`status_test.cc:86,94`) recover
`ENOENT` from an annotated `ErrnoToStatus`. So add context to an errno
status with `StatusBuilder`, never by rebuilding it with
`absl::Status(code, message)` (that drops the payload and `StatusToErrno`
falls back to its code table). Not verified: `.SetCode()` on an errno
status (nothing does it). The streamed text is joined as `original;
added`, so start it with words, not `;` or a space.

**Codes** (production constructor counts):
- `kFailedPrecondition` (16): a startup check failed (`main.cc:144,186,300`),
  the cache database is corrupt or belongs to another filesystem
  (`migrate.cc:54,75,301`, `backing.cc:483`), an object used in a state it
  cannot be (`sqlite.cc:335`).
- `kNotFound` (10): the cache has no such row; callers use
  `absl::IsNotFound` (`metadata_cache.cc:88`, `mount_fds.cc:25`).
- `kInternal` (5, and every `RET_CHECK`): a broken invariant, or a libfuse
  call that failed without an errno (`main.cc:483-531`): a bug in dcfs.
- `kInvalidArgument` (4): malformed input (`file_handle.cc:83`).
  `kAborted` (2): the inode changed since the mutation resolved it; the
  caller retries three times, then `EAGAIN` (`metadata_cache.cc:1413`,
  `dir_cache_fs.cc:824-831`). `kUnimplemented`, `kAlreadyExists`,
  `kResourceExhausted`: as named.
- `kUnavailable` is BUSY and LOCKED from SQLite (`EAGAIN`: retry). A
  failure of the cache database's storage (`SQLITE_IOERR`,
  `SQLITE_READONLY`) keeps the code and carries an errno payload `EIO`
  (`sqlite.cc`, item 1: an error the kernel should see as a given errno is
  built with that errno), so that a caller is not told to retry it.
- A status that reaches a FUSE reply and means something to the client
  carries an errno (item 1); without one `StatusToErrno` uses its code
  table (`kInternal` becomes `ELIBBAD`, `kFailedPrecondition` `EBUSY`): a
  diagnostic, not an answer.

<a id="rule-status-messages"></a>
**Messages (russ's rules for accumulating Status messages).** A status
gathers text as it travels up the call chain, joined as `first; added;
added`, so each function adds only what the reader above it cannot know.

1. **The function that creates the error says what it was operating on,
   not why.** `ErrnoToStatus(errno, "openat(5, <name>)")` or
   `NotFoundErrorBuilder() << "No cached inode " << id`; never `"... while
   reading the directory"`: the callers add that.
2. **A function that passes a status through adds what it asked the
   failed callee to do, not what it is itself doing.** Describe the call
   (`"while opening the backing file"`), not the enclosing function (not
   `"while in Release"`), and not the arguments it passed: the callee
   names them if they matter. Describe an argument the function was given
   only if it did not pass it to the callee that failed and naming it
   makes the message easier to read.
3. **No terminal punctuation**, so that a caller can append.
4. **Capitalise the first error, not added context.** The first word of
   the first error is capitalised (`No cached inode 7`) unless it is an
   identifier: a syscall, function or flag name (`fstat`, `DeviceId::Parse:
   expected a 24-byte value`, `--cache_db is a symlink`). Context added
   later starts in lower case (`while opening the backing file`) and does
   not begin with `;` or a space.
5. **Not every function needs to add context**: a bare
   `RETURN_IF_ERROR(Foo())` is right when the callee's message
   already says it. Do not add a line that repeats the callee's.

A syscall failure names the call and the arguments that identify the
object: `openat(%d, <name>)` (`syscalls.cc:39`); a bare name when every
argument is a descriptor (`"fstat"`). A name, symlink target or xattr name
from the backing filesystem goes through `EscapeBytes` (`dcfs/escape.h`)
in every message and log line (`backing.cc:387`; `docs/design.md`, "File
names are bytes"). Paths dcfs builds (`/proc/self/fd/N`) and flag values
are text.

Example, with the helpers of this tree (`Seek` and `ReadContents` are
illustrative):

```
absl::StatusOr<std::string> Open(std::string_view path) {
  return NotFoundErrorBuilder() << "Could not find " << EscapeBytes(path);
}
absl::StatusOr<std::string> ReadAtOffset(const BackingFile &file,
                                         off_t offset) {
  RETURN_IF_ERROR(Seek(file, offset)) << "while seeking the file";
  ASSIGN_OR_RETURN(
      std::string contents, ReadContents(file),
      // `offset` is named because it was not passed to ReadContents
      _ << "while reading the file contents at offset " << offset);
  return contents;
}
```

A failure of `Open` reads `NOT_FOUND: Could not find <path>` plus whatever
its callers added; of `ReadContents`, `<callee's message>; while reading
the file contents at offset 4096`. The text recurses readably without
repeating itself, because each added piece says something new.

<a id="rule-status-never-dropped"></a>
**A Status is never dropped from a message** (russ, 2026-10-17: "*ALWAYS*
include the Status if you have one in the message. Dropping a Status without
logging or returning it silently suppresses the root cause of errors! Also an
aside: Status implements AbslStringify. So it should be `StrCat("open ",
path, ": ", status)`.").

There are three kinds of message (russ: "there's three types of messages: 1. I
succeeded in doing the thing 2. I failed in doing the thing 3. The infrastructure
underneath me failed ... It's really 3 where the full debugging payload for a
Status comes into play"; and "finding a corrupt database is fsck working, not
failing. So `.ToString()` or even `.message()` is appropriate (assuming Status
is warranted at all)"):
1. **Success**: I succeeded in doing the thing.
2. **Domain outcomes**: I failed in doing the thing (fsck findings, benchmark
   skips). These stop carrying a Status where practical: fsck findings become
   plain results (the `CacheReport`'s words), and benchmark skips say what could
   not be measured. Where a lower layer's `Status` is itself the domain answer,
   convert it through one helper, `StatusToString(const absl::Status&)`
   returning its `.message()`, which the `status_message` matcher exempts;
   nothing else calls `.message()`.
3. **Infrastructure failures**: The infrastructure underneath me failed. A
   failed `Status` that is not returned is logged or put into the message that
   replaces it, whole: `absl::StrCat(what, ": ", status)` or `LOG(...) <<
   status`, for a `StatusOr` its `.status()`, keeping the whole Status with its
   full debugging payload in logs and in report lines alike. In one-line
   console output where the trace cannot be split across lines (the invariant
   checker), `status.ToString()`.

Never call `status.message()` directly, which drops the code and payloads (the
errno); and never use fixed text (`SkipWithError("open failed")`) where a
status was an infrastructure failure in hand. Tests assert on a status with
`StatusIs(code, message_matcher)`, not on `.message()`. Mechanical: the
`status_message` matcher (`tools/style_matchers/status_message.query`) refuses
every call of `absl::Status::message()` in `dcfs/`, `tools/` and `bench/`, with
no allowlist except `StatusToString(const absl::Status&)` and `SerializeStatus`
(`dcfs/testonly/status_wire`). Serializing a Status is an allowed use, but a
Status carries payloads that must survive, so there is one place that serializes
a Status (russ, 2026-10-18: "I'd rather we have one place that knows how to
serialize a status, and it get used everywhere."):
`SerializeStatus`/`ParseStatus` over a testonly protobuf message (code, message
bytes, payloads), used everywhere a Status crosses a process boundary.
`SerializeStatus` lands with 25.34 in `dcfs/testonly/status_wire`.
Never rebuild a Status from its parts (`ErrnoToStatus` over a carried message
doubles the strerror suffix). `status_dropped` reports
a failure branch (`if (!s.ok()) return false;`) that never mentions the status
(report only: some are legitimate domain answers, such as a predicate that is
false when the probe failed).

**Return a failed status or log it, never both** (1.7).

<a id="rule-no-intentional-crashes"></a>
### 1.6b No intentional crashes

russ, 2026-10-09: "no intentional crashes. E.g. no use of `LOG(FATAL)` or
`CHECK` (`RET_CHECK` is ok because it doesn't crash). I understand the
necessity sometimes, but try hard to avoid it (for instance, another
style rule that's in an Abseil TOTW somewhere: don't call methods that
can fail inside constructors, instead add a static Create method). If
you _really_ feel you need a crash, bring it to me for review and I'll
consider on a case-by-case basis." (The rule lived only in plan step 25.9
until 2026-10-10; this section is it.)

- **Production code** (`dcfs/`, `bench/`, the shipped `tools/*.c`) has no
  `LOG(FATAL)`/`LOG(QFATAL)`, `CHECK*`, `QCHECK*`, `DCHECK*`, `abort()`,
  `assert()`, `std::terminate`, or an `exit()` standing in for an error
  return. A failure is a `Status`; an invariant is a `RET_CHECK`, which
  returns `kInternal`. Fallible construction is a static `Create`
  returning `StatusOr` (TotW #42, and the Google style guide's "Doing Work
  in Constructors").
- **Every remaining crash site is one russ approved**, listed in the
  allowlist of the check that finds it with his approval date and the
  reason; nothing else. No crash site of ours remains (25.9, 25.9b):
  `fuse_ops.cc`'s null checks were deleted (1.10a), `RestoreRoot` poisons
  the backing door (below), `FuseRequest::ReplyNone` refuses and logs a
  second reply, and `ForkSplit`'s parent returns the exit status that
  `ForkSplit` `_exit`s with. The third-party `abort` and `exit` paths in
  the shipped binary (Abseil's raw logging, symbolizer, fatal log message
  and flag parsing; libfuse's high-level API, signal, io_uring and mount
  helpers; libnuma) are `allow` lines in `tools/banned_symbols.txt`, each
  naming the object, why dcfs does not reach it, and russ's approval
  (2026-10-17).
- <a id="rule-tests-may-crash"></a>
  **Tests may crash on what is not under test, and must not ASSERT it**
  (russ, 2026-10-09): "crashes are permitted in tests when invariants
  fail that aren't under test ... The inverse applies too. Don't
  ASSERT/EXPECT properties that aren't under test ... there's a clear
  distinction between 'the test failed' and 'the infrastructure failed to
  run the test'." Setup that is not under test uses Abseil's plain
  `CHECK`/`CHECK_OK` and, for a `StatusOr`, `CHECK_OK_AND_ASSIGN(lhs,
  expr)` in the style of `ASSIGN_OR_RETURN` (russ: no custom helper
  beyond that macro; "googletest understands the difference between 'the
  process crashed' and 'ASSERT/EXPECT failed'"). `CHECK_OK` for setup is a
  rule of thumb (section 1.6, item 6): `ASSERT_THAT(..., IsOk())` on a setup
  line is also fine. `ASSERT_*`/`EXPECT_*` are for the property the test is
  about.
- **Poisoned global state is a subsystem that refuses at its door, not a
  crash** (russ, 2026-10-11, on RestoreRoot: a `Status` "means we maybe need
  a style guide exception for the times when global state is poisoned and
  it's now a disaster to proceed ... That's an option! Make all filesystem
  interaction go through a wrapper that can poison itself. Then we don't
  have to crash outright and can just make the 'fs interaction' subsystem
  be broken."). A failure a caller must not be able to ignore is not
  conveyed in a `Status` the caller inspects; the subsystem whose state is
  poisoned records that itself, every entry point of that subsystem refuses
  from then on, and whatever runs the subsystem asks it at its own door
  and begins the orderly shutdown. For the backing filesystem
  (`dcfs/backing_door.h`): every backing syscall is made by a door-guarded
  function of `backing_syscalls.h` (namespace `dcfs::backing`, CamelCase:
  `backing::Read`, `backing::Openat`; 25.57), whose dependents the build graph
  limits to `backing.cc` and its lower layers, startup, the mount.dcfs
  wrapper's modules and tests (`dcfs/backing_syscalls_users.txt`, 1.8), and
  each function's first line is the one guard,
  `RETURN_IF_ERROR(BackingDoor())`, followed by the thin `syscalls::` call of
  the same name (the layering is `backing::ReadFile`, `backing::Read`,
  `syscalls::read`, `::read`). The thin `syscalls::` functions pass no door,
  so one that has a `backing::` twin is called by nothing but its twin; dcfs's
  own descriptors (a pipe, a socket, a procfs file, the unit tests of the thin
  `read` itself and a test's read of a guest pipe) are the listed exceptions.
  dcfs's own files off the backing filesystem (the daemon's lock
  file in `/run/dcfs`) use `syscalls.h`'s by-path calls, which have no twin,
  so a poisoned daemon still releases its lock. A credential switch that
  cannot be undone calls `PoisonBacking()` (`RestoreRoot`), every `backing::`
  function then refuses with `EIO`, and `SessionLoop::Run` checks the door
  before each
  message, serves nothing more and returns the refusal, so the daemon
  unmounts, keeps its dirty set and exits non-zero. No global session
  pointer: the loop that owns the session ends it. The poisoned flag is
  the one global of the daemon (1.8). The door stays free functions, not
  an injected `Backing` object (1.6, "Decision, no `Backing` class").
  `tools/style_matchers/backing_door_guard.query` reports a function of
  `dcfs::backing` in `backing_syscalls.cc` or `.h` whose body does not
  call `BackingDoor()`;
  `tools/style_matchers/thin_syscall_twin.query` reports a call of a thin
  `syscalls::` function that has a `backing::` twin (its names are checked
  against `backing_syscalls.h`) anywhere but in the two layers themselves,
  and the sites on dcfs's own descriptors are
  `tools/thin_syscall_twin_sites.txt`, a list that only shrinks (a new site
  calls the twin); and
  `BackingSyscallsTest.EveryWrapperRefusesOnceTheDoorIsPoisoned` walks
  every `backing::` function (a new function joins its list) to show each
  refuses before its syscall.
- **Mechanically** (25.9b): `tools/banned_symbols.txt` bans `abort`,
  `exit`, `__assert_fail`, `std::terminate` and Abseil's fatal and
  debug-fatal log messages (`CHECK*`, `LOG(FATAL)`, `DLOG(FATAL)`) in the
  shipped binary; Abseil's headers put `__assert_fail` and the compiler's
  `__clang_call_terminate` puts `std::terminate` into every object, so
  those allow lines name the functions they cover (`via`), and a function
  of ours that references either, or any reference from data, is still a
  violation. `tools/style_matchers/check_in_production.query` (25.21)
  reports a `CHECK`, `QCHECK`, `DCHECK`, `LOG(FATAL)`, `LOG(DFATAL)`,
  `DLOG(FATAL)`, `ABSL_RAW_CHECK`, an `ABSL_RAW_LOG` or `LOG(LEVEL(...))`
  whose severity is not INFO, WARNING or ERROR (or a choice between them),
  `assert`, `abort`, `std::terminate`, `exit` or `quick_exit` (not a forked
  child's `_exit`) in any file that is not `*_test.cc` or under
  `testonly/`; its allowlist has no such site.

<a id="rule-function-shape"></a>
### 1.6a Shape of a function that does several things

**The principle behind every rule in this section** (russ, 2026-10-11):
"the region of code you should have to read to understand that same
region of code should be as small as possible. If I have to look far
away to see 'oh, the else branch on this if statement is only reachable
in the happy path of the thing we did before', that's a long-distance
jump I have to do to understand the code." Each rule below removes a
kind of long-distance jump: handling a failure next to the call that
produced it (not in an `else` three branches down, not in a status
checked later); undo declared beside the thing it undoes and cancelled
at the one commit point; a bare call whose signature says it cannot
fail (no checking elsewhere to find out); a helper when the same
handling repeats, so the reader learns it once; a kept ladder with its
reason at the declaration, so the reader need not reconstruct it; and
1.10a's "no code for the impossible", because a branch that cannot be
reached makes the reader search for how it could be. clang-tidy's
cognitive-complexity threshold (nesting-weighted) is the mechanical
proxy for the same thing. When two shapes both obey the letter of these
rules, pick the one that keeps the reader's eyes in one place.

russ, 2026-10-10, rewriting `SwitchTo` in `backing.cc`. The shape he
wants, as the worked example:

```c++
absl::StatusOr<SavedGroups> SwitchTo(const Credentials &caller) {
  RET_CHECK_EQ(FsUid(), 0u) << "credential switch already active";
  RET_CHECK_EQ(FsGid(), 0u) << "credential switch already active";
  ASSIGN_OR_RETURN(SavedGroups saved, GetGroups());
  absl::Cleanup restore_root = [&saved] { RestoreRoot(saved); };
  RETURN_IF_ERROR(syscalls::setfsgid(caller.gid));
  RETURN_IF_ERROR(syscalls::setgroups(caller.groups));
  RETURN_IF_ERROR(syscalls::setfsuid(caller.uid));
  std::move(restore_root).Cancel();
  return saved;
}
```

Why `setfsuid` returns a `Status` here when the syscall reports no error:
russ, 2026-10-10, once the reviewer showed an unmapped id is possible
under idmapped mounts: "Ok, so it's possible then. In that case, do the
check in syscalls.h and make the setfsgid/setfsuid functions return a
Status." The wrapper refuses the query sentinel (-1) with EINVAL, calls
the syscall, reads the id back with the sentinel form, which setfsuid(2)
documents as the only way to detect failure, and returns EPERM if it did
not take. That is 1.5's "failure comes back inside the result, decoded by
the wrapper" case, and the caller is back to the general form with no
guard and no comment.

(russ's original had `absl::Cleanup restore_root([&saved]() {...});` and
a `// ... is guaranteed to never fail` comment on each bare call; the
form above applies the rulings of 2026-10-10 below.)

What it replaced had an `absl::Status status;` filled by three
`if (status.ok())` steps, a nested block for the last one, a hand-written
`RestoreRoot` in the error branch, read-back checks for a case no FUSE
request can produce (the kernel never sends a request whose uid or gid
is unmapped in the connection's user namespace: `fuse_simple_request`
fails the caller with EOVERFLOW first, fs/fuse/dev.c), and
`dcfs::`-qualified names.

- **Do the thing; if it broke, handle and return; do the next thing**
  (rule). russ, 2026-10-10: "The general form for code should be:

  ```c++
  do thing;
  if (thing broke) {
    handle error
    return error code;
  }
  do next thing;
  ```

  So the happy path is the unindented one. Then, if you don't need
  special logic for handling the error, you can get rid of the `if` using
  RETURN_IF_ERROR or ASSIGN_OR_RETURN. But the 'do thing, handle error,
  do next thing' pattern is the pattern to follow." Preconditions and
  invariants are `RET_CHECK`s at the top, which are the same shape with
  the handling folded in. After them the body reads top to bottom as the
  sequence of effects; every failure is handled right after the call that
  can produce it, in an `if` that ends with a `return`, so there is no
  `else`, no `if (ok) { next thing }` nesting, and no `status` carried
  across statements to be checked later. A happy path that is indented
  is failure handling written in the wrong place: move it.
- **The message about a failure is written where the failure is found,
  even when the function carries on** (russ, 2026-10-11, on
  `RaiseFileLimit`'s `if (second.ok()) { LOG(WARNING) ... } else { LOG ...
  }`: "why are we logging a warning if the status we just checked is ok?
  I had to read further up in the function to understand. You should be
  doing the logging of the warning in the if statement above it which
  currently is just `if (first.ok()) return;` as since it's the error
  handling line following the setrlimit call, it's logically 'attached'
  to it."). The handling of a failure, a return or a log line or a
  fallback, sits in the `if` right after the call; a later branch never
  explains an earlier failure. So: `setrlimit(want)`; `if (!ok) { LOG the
  nr_open refusal; fall through to the hard-limit attempt }`;
  `setrlimit(hard)`; `if (!ok) { LOG that too; return; }`.
- **Blank lines separate the things a function does; error handling is
  part of its thing** (russ, 2026-10-11): "use empty lines between
  different 'things' that the function does (not error handling, that's
  part of the 'thing'). If you have a hard time teasing out the things the
  function does into logical blocks, you've maybe got them too coupled
  together like in RaiseFileLimit today." A block is a call and its
  handling; the next block starts after a blank line; a block with no
  name that could be written above it as a one-line comment is a sign the
  function's things are tangled, and a function whose blocks are many is
  a function to split along those blank lines.
- **Undo is an `absl::Cleanup` declared right after the thing it undoes,
  and success cancels it** (rule). Each early return then undoes exactly
  what happened before it with no code of its own, and the commit point
  is the one `std::move(x).Cancel()` line. Hand-written undo in an error
  branch (`if (!status.ok()) { RestoreRoot(saved); return status; }`) is
  the shape to refuse.
- <a id="rule-signature-says-can-fail"></a>
  **The signature says whether a call can fail; nothing else needs to**
  (russ, 2026-10-10: "If the syscall can fail it returns a Status, and
  Status cannot be silently ignored (it has `[[nodiscard]]`)"). A
  `syscalls::` wrapper for a call that can fail returns `absl::Status` or
  `StatusOr`, which the compiler refuses to drop; one for a call that
  cannot fail returns its value or nothing (`syscalls::setfsuid` returns
  the previous uid, `syscalls.h:34`). So a bare call is correct by
  construction and needs no comment, no result check, no read-back and no
  branch (1.10a). The one thing to get right is the wrapper's signature
  (section 1.5): a syscall that can fail must not be wrapped as if it
  could not.
- **Comments are facts at the line that needs them** (rule). The header
  says what the function does and the one non-obvious constraint (here:
  fsgid and groups before fsuid, and why); it does not narrate the
  statements.
- **Prefer a `Status` consumed by the statement that makes it**
  (preference, not a rule; russ: "Sometimes you need to do something in
  between, but prefer other constructs if possible").
  `RETURN_IF_ERROR(f())`, `ASSIGN_OR_RETURN`, `RET_CHECK`. A
  `Status` variable that outlives one statement, and a ladder of
  `if (status.ok())`, is the failure path written by hand and hides which
  call failed; reach for it only when something must happen between the
  failure and the return that a `Cleanup` cannot express, and say what.
- **Rulings from the first style review (25.15; orchestrator's rulings,
  2026-10-10, under russ's "use your judgement"; russ may override any):**
  1. When one function handles the same failure after several calls, the
     calls move into a helper returning `Status`/`StatusOr` written with
     `RETURN_IF_ERROR`/`ASSIGN_OR_RETURN`, and the caller handles the
     failure once. A lambda that captures and changes the caller's
     locals, or a copied handler, is the sign.
  2. A type whose destructor does the scope-exit work (`cache::Mutation`
     ends itself) is the Cleanup: no explicit call before an early
     return. An explicit call only where the work must happen before
     later code in the same scope, with a comment saying what must
     follow it.
  3. A conditional second step (`if (s.ok()) s = Next();`) becomes a
     helper written with `RETURN_IF_ERROR`, even for one use: a free
     function in the `.cc`'s anonymous namespace when the public
     interface suffices.
  4. Two statuses that may both fail are never joined (russ,
     2026-10-10: "If two statuses may fail, it's often ok to just return
     the first. Usually, the second is a consequence of the first so is
     less useful anyway. Don't try to join Statuses."). Return the first;
     the second is returned only when the first succeeded. No
     "additionally, ... failed" builders, no `Status::Update`.
  5. A bare call of a cannot-fail wrapper carries no "cannot fail"
     comment (1.5 says why). Where such a call silently ignores some
     inputs, the first question is whether the input can arrive at all;
     if a configuration we may adopt makes it possible, the wrapper
     checks and returns a `Status` (russ, 2026-10-10: `setfsuid`,
     `setfsgid`); if it is a true invariant, it is asserted as a guard
     (`RET_CHECK_NE`), never described in a comment (russ: "This kind of
     case deserves a RET_CHECK_NE rather than a comment").
  6. A Cleanup is declared `absl::Cleanup name = [captures] { ... };`
     (Abseil's documented form, no empty parameter list).
  7. A body that must hand its `Status` to a decision made after it (a
     short listing whose result the caller checks later) is a helper
     taking the output container by reference, not an immediately
     invoked lambda. Ruling from the 22.5 style review, made by the
     orchestrator under russ's rulings above.
- <a id="rule-program-output"></a>
  **Program output is `absl::PrintF`/`FPrintF`/`SNPrintF`/`StrFormat`,
  never iostreams and never the C printf family** (russ, 2026-10-10: "I
  agree", after asking what the 19 sites do: `--version` lines,
  usage, fsck.dcfs's report routed to stdout or stderr by status, bench's
  messages and its `snprintf` into dm ioctl structs' fixed `char[]`
  fields). The output is interface, not logging, so it keeps its bytes and
  its stream; only the formatting call changes to the type-checked one
  (`absl::SNPrintF` takes the same buffer and size). Log lines are `LOG`.
- **Mechanically** (25.21, 1.1): clang-tidy's `readability-else-after-return`
  (which covers `return`, `break`, `continue` and `throw`),
  `readability-misleading-indentation` and
  `readability-function-cognitive-complexity` with `Threshold: 15` (tighten
  as the tree allows, never loosen without russ; a finding reads "break up
  this function"; the complexity of a macro's expansion is not counted).
  `status_uninitialized.query` reports (does not fail on) a `Status` or
  `StatusOr` local declared without an initializer, and
  `happy_path_nested.query` an `if (x.ok())` with three or more statements in
  its block, directly in a function body. The accumulator preference is not
  enforced.

### 1.7 Logging

Abseil logging, `absl/log/log.h` and `absl/log/check.h`, with Abseil's own
semantics and flags and nothing on top: no wrapper macros, no `DLOG` (the
shipped binary is the tested one), no `--log_dir`. `main.cc` sets the
default stderr threshold to WARNING before flag parsing (russ: errors and
warnings are visible by default); `--stderrthreshold=0` adds INFO,
`--minloglevel` drops levels everywhere, `--v` and `--vmodule` turn on the
verbose levels below. Rate-limit a site with `LOG_EVERY_N`,
`LOG_EVERY_N_SEC` or `LOG_FIRST_N` where it can fire per request; there is
no blanket rule. A daemonised dcfs's stderr is `/dev/null`: it logs to
syslog, at or above the same `stderrthreshold` (docs/design.md,
"Daemonization").

<a id="rule-logging-levels"></a>**Levels (russ, 2026-10-08).**
- `FATAL` (`CHECK`): dcfs cannot continue safely: a violated invariant, or
  a cache whose schema or identity cannot be reconciled.
- `ERROR`: the caller got an error that dcfs produced rather than one it
  forwarded from the backing filesystem, or dcfs refused to do its job:
  startup refusals, a failed reply or close, a cache-disk I/O error shown
  as `EIO`, a backing change that could not be recorded, a failed recovery
  probe.
- `WARNING`: nothing failed for the caller but state is degraded or
  surprising: an out-of-band change, recovery after an unclean shutdown, a
  loose cache mode, a missing kernel capability with a fallback.
- `INFO`: the lifecycle narrative: start (source, cache, mount point,
  options), the recovery summary with counts, each sync point with rows
  cleared and duration, shutdown clean or unclean with the reason, and the
  first backing access after an idle period.
- `VLOG(1)` (`--v=1`): one line per request that reached the backing
  filesystem, and why. `VLOG(2)`: every request with its reply. `VLOG(3)`:
  SQL statements and step counts. A message that builds strings is guarded
  with `VLOG_IS_ON(n)`: the hot paths stay cheap at the default level.

<a id="rule-status-or-log"></a>
**Return a failed Status or log, never both.** A function that returns a
non-OK status does not also log it: its caller, or that caller's caller,
logs it with more context, so logging in both places prints the same
failure twice, the inner line with less context. Two exceptions:
1. The outermost caller of a request, the FUSE operation handler that
   turns a status into an errno reply (`FuseRequest::ReplyFailure`), logs
   `ERROR` for an error dcfs produced, and does not for one forwarded from
   the backing filesystem (`ENOENT` from the backing is the answer, not a
   dcfs failure; `--v=2` shows the reply).
2. A fire-and-forget path with no caller to return to (a `Release` after
   the reply, `main`'s shutdown, a destructor) logs what it could not do
   and returns nothing.

A status that is consumed (retried, turned into "unknown", or ignored on
purpose) is logged where it is consumed, once.

The status goes into the line whole (`LOG(ERROR) << status`, `StrCat(what,
": ", status)`), never as `status.message()`: 1.6, "A Status is never
dropped from a message".

### 1.8 The dcfs invariants as code rules

The review checklist of `docs/plan/process.md`; the reviewer greps for
each.
- <a id="rule-context-first"></a>
  **`Context &ctx` first** in every function that reads or writes the
  cache database, mount table, fill guards or dirty set (`const Context &`
  to only read, `cache::BeginFill`). Backing helpers that touch only a
  descriptor take none (`backing::ReadFile(int fd, ...)`). Exception: the
  protocol-event scopes take the recorder first (`protocol_events.h:381`).
- <a id="rule-no-globals"></a>
  **No globals, singletons or `thread_local`** (0 of each, but the backing
  door's poisoned flag, `backing_door.cc`: russ, 2026-10-11, 1.6b). Shared
  state lives in `Context` (`context.h:84`) or in an object the caller
  owns.
- <a id="rule-no-paths-after-startup"></a>
  **No paths after startup.** Objects are reached by descriptor or file
  handle (`FileHandle::Open`); a child is `openat(dir_fd, name, ...)`, never
  a joined path. Only startup uses a path (SOURCE, the cache database).
- **Syscalls that can reach the backing filesystem, i.e. anything given a
  backing fd, file handle or name, are made only in `backing.cc`**, where
  the idle guarantees are reasoned about, and in the lower layers it is
  built from and that only it calls: `file_handle.cc` (`name_to_handle_at`,
  `statx`, `openat`, `open_by_handle_at`) and `device_id.cc` (`fstatfs`,
  `ioctl`); plus startup in `main.cc` (`openat` of `--source`, `fstat`).
  Process-local syscalls (resource limits, credentials, `/proc` reads, the
  cache database file, mount tables) may call the `syscalls::` wrappers
  directly from any file; `syscalls.h`'s by-path `open`, `mkdir`, `unlink`,
  `stat`, `symlink` and `readlink` are for dcfs's own files off the backing
  filesystem (the daemon's lock file and links in `/run/dcfs`, the fusectl
  directory) and never take a backing name. The split is enforced by the
  golden and a check: the door-guarded backing functions are
  `//dcfs:backing_syscalls`
  (`backing_syscalls.h`, namespace `dcfs::backing`), the thin layer is
  `//dcfs:syscalls` (`syscalls.h`, open to every target), and
  `//tools:backing_syscalls_users_test` compares the targets that depend on
  the former with `dcfs/backing_syscalls_users.txt` (a new dependent is a
  reviewed edit; `dir_cache_fs` and `metadata_cache` are not on the list).
  The thin functions that have a `backing::` twin are called by nothing but
  their twins, which the `thin_syscall_twin` check enforces (1.6b), so the
  list stays the set of targets that reach the backing filesystem. That is
  why the door functions are a library of their own (section 1.5): the split
  makes the invariant a property of the build graph, which keeps the fault
  sweep and the trace recorder, both hooked at `backing.cc`, complete.
  `mounts_below` is on it for its `backing::Statx` of the source (it reads
  `/proc/self/mountinfo` through the thin `ReadProcFile`, a listed site). The
  mount.dcfs wrapper's modules `remount` (a mount), `startup_channel` (a
  `backing::Openat` of `/dev/null`; its pipe read is a listed site) and `fsck`
  are on it too; `absolute_paths` is not (only its test is).
  Only the three wrapper files call libc
  directly. `cache::` is pure SQLite: it never sees a descriptor.
- <a id="rule-flock-gate"></a>
  **A cache database is locked only through `InstanceLock`** (orchestrator
  ruling, 2026-10-21, from the 26.46 reviews, under russ's "add a single
  source of truth for the lock"). `dcfs/instance_lock.h` is the one
  definition of what a new instance needs from the one before it: the daemon
  and fsck.dcfs take the lock through it, and the umount helper waits for it
  through it, so the helper cannot wait on anything but what the next start
  checks. `flock(2)`'s wrapper is its own target, `//dcfs:syscalls_flock`, and
  `//tools:flock_users_test` compares its direct dependents with
  `dcfs/flock_users.txt`: in production code `instance_lock` and the umount
  helper's lock files; a new dependent is a reviewed edit.
- <a id="rule-no-txn-across-syscall"></a>
  **No transaction spans a backing syscall.** Backing I/O first, then one
  short synchronous transaction (`ctx.db.Transaction(...)`); no statement
  cursor held across a syscall; `AsCaller` wraps one syscall.
- <a id="rule-tri-state-records"></a>
  **Tri-state records.** A record mirroring the backing filesystem is
  present, absent or unknown; a mutation sets it unknown before the
  backing syscall and present or absent after; a failure leaves it unknown.
- <a id="rule-protocol-change-updates-model"></a>
  **A protocol change updates the TLA+ model** in the same change
  (section 6).
- <a id="rule-names-are-bytes"></a>
  **Names are bytes**: `std::string`/`string_view`, `char *` only at the
  syscall, SQLite and libfuse boundaries (1.2, "No `char *` for strings"),
  `EscapeBytes` when printed, `memcmp` order.
- <a id="rule-requests-cancellable"></a>
  **Requests are cancellable** (from phase 22): an operation over about
  100 ms checks for interruption at safe points and has a cancellation
  test.

### 1.9 Comments and documentation standards

russ, 2026-10-12: "Comments explain invariants and the non-obvious why, never
the obvious what or how." Apply the core principles:

- <a id="rule-comments-self-explanatory"></a>
  **Self-explanatory code first.** Express preconditions, valid states, and
  argument order through the type system (`DeviceId` in dcfs/device_id.h,
  `FileHandle` in dcfs/file_handle.h), RAII wrappers (`FileDescriptor` in
  dcfs/fd.h), `static_assert`, and C++20 `requires` concepts. Zero comments on
  obvious accessors, getters, setters, or standard operators (`operator==` on
  `DeviceId` needs none). If a comment merely restates what the types, names,
  or compiler checks say, delete the comment.
- <a id="rule-comments-invariants"></a>
  **Document timeless invariants, footguns, and deliberate omissions.** Comments
  are strictly reserved for things the type system cannot express:
  - *Deliberate design omissions*: Why an obvious method or capability was
    intentionally excluded. `ReadOne` (dcfs/metadata_cache.cc) stops after the
    first row and does not step a second time to check for the end: a step per
    lookup is what the budget counts (test/qemu/guest/syscall_budgets.txt), and
    a lookup whose result cannot have more rows does not need it.
  - *Concurrency & memory-ordering protocols*: dcfs is single-threaded today
    (docs/design.md). When threads or coroutines arrive, a non-obvious memory
    order or lock-ordering protocol gets its comment here, naming the other
    side of the pairing.
  - *Subtle kernel / hardware caveats*: Traps, signal safety, or platform
    behaviors. `setfsuid(2)` reports no failure and returns the previous fsuid,
    so `fsuid()` passes -1 (which changes nothing) and reads the value back
    (dcfs/syscalls.h); `setfsuid()` checks that read-back.
  - *Permanent bug workarounds*: Workarounds for infrastructure defects citing
    permanent trackers. Where the defect is a filesystem's behavior with no
    tracker, say what it does and what dcfs does about it: ext4 casefold
    (`chattr +F`) makes lookups case-insensitive, so dcfs refuses the
    `FS_IOC_SETFLAGS` that sets it (dcfs/dir_cache_fs.cc, step 23.7).
- <a id="rule-no-echo-docstrings"></a>
  **Ban redundant method-name-echoing docstrings.** Never write a docstring
  whose words simply mirror the function name and arguments. Bad (the real
  declarations in dcfs/backing.h, with the echoing comment that would replace
  their real ones):
  - Bad: `// Syncs the file descriptor.`
    `absl::Status FsyncFd(int fd, bool datasync);`
  - Bad: `// Unlinks the name in the parent.`
    `absl::Status UnlinkAt(Context &ctx, const Credentials &caller, InodeId parent, std::string_view name, int flags);`
  - Bad: `// Returns the generation.`
    `absl::StatusOr<uint64_t> ReadGeneration(int opath_fd, mode_t mode);`
  Only document a method if it has non-obvious lifetime bindings
  (`ABSL_ATTRIBUTE_LIFETIME_BOUND`), transfer of ownership, side-effects, or
  concurrency preconditions.
- <a id="rule-comments-lower-layer"></a>
  **A comment in a lower layer says what its function does for any caller.**
  Why a particular caller calls it is written at that caller (russ,
  2026-10-17: "You stated exactly the reason why.").
- <a id="rule-comments-name-source"></a>
  **Code added for a reason names its source**: the code that needs it
  (`dir_cache_fs.cc:532`), the audit finding (`audit-tristate F1`,
  `context.h:37`), the conformance case ("found via pjdfstest's chmod/02.t:
  a name one byte past NAME_MAX got ENOENT ... instead of ENAMETOOLONG",
  `backing.cc:1185`), the model step (`// Model: UnlinkPhase1's ENOENT
  branch`, `dir_cache_fs.cc:836`) or the commit (`fuse_request_channel_
  test.cc:1`: "Regression test for 0795d12").
- **A kernel citation gives the path in the kernel tree, the line, and the
  kernel version it was read at (once per comment), e.g.
  `fs/ext4/namei.c:1768` (Linux v7.3-rc4); never a path on a developer's
  machine.** russ, 2026-10-17: "Yes."
- <a id="rule-comments-length"></a>
  **Length**: one to three lines for a block, up to about ten for a non-local
  invariant; longer reasoning goes in `docs/design.md` and the comment points
  to it. No restating the code, no changelog ("fixed in step N" is the
  commit's). The length limits apply to TLA+ comments too: a model's long
  argument lives in `formal/README.md`, and the module comment points to it.
  Ruling from the 22.5 style review, made by the orchestrator. A comment whose
  content is a list of kernel citations (a kernel-facts pin) may run to about
  20 lines, and a file whose citations all share one kernel version may state
  that version once in its header (orchestrator ruling, 2026-10-18, from the
  17.6 style review).
  `tools/repo_shape.py` refuses a comment block of more than ten lines
  directly above code (more than 20 when most of its lines hold a
  `path:line` citation; a line-1 `#!` line and an `SPDX-License-Identifier`
  line do not count), except the blocks counted in
  `tools/repo_shape_comment_blocks.txt`, a list that only shrinks. It reads
  the comments of `.c`, `.cc`, `.h`, `.py`, `.sh` and `.bzl` files and BUILD
  files; a `.tla` comment is not scanned.
- <a id="rule-no-step-numbers-in-comments"></a>
  **No plan-step number in a code comment** (`.c`, `.cc`, `.h`, `.py`, `.sh`,
  `.bzl` and BUILD files): "step 23.2" is a ledger reference that goes stale and
  tells the reader nothing about the code; the commit that introduced the
  line names the step, and the comment says the non-obvious why. A Python
  docstring is a string, not a comment, and is not checked.
  `tools/repo_shape.py` refuses a new one, except those counted in
  `tools/repo_shape_step_numbers.txt`, a list that only shrinks. Source: plan
  step 25.45 item 4, from the 2026-10-18 analysis of the review-findings
  ledger (the entry's words, not russ's); it replaces the plan step this
  section once listed as a source.
- `/* */` only for argument names (`/*is_dir=*/false`) and in `tools/*.c`.
- <a id="rule-sync-point-terms"></a>**Sync-point terms** (russ, 2026-10-18,
  "Sorry, what? fsync _is_ a sync point, just not a syncfs point."). `FSYNC`
  and `FSYNCDIR` are sync points, "a file's sync point", and run no syncfs;
  the timer-driven one is "the periodic sync point". An interruption point's
  name says where it is, not which operation owns it (russ, 2026-10-18, "Huh?
  Why not 'an fsync's interrupt point'?", then "Do it."): "a create's
  syscall", "an fsync's syscall".

### 1.10 One abstraction over variants; branching is discouraged

- <a id="rule-one-abstraction-over-variants"></a>
  **One abstraction over variants, not an `if` at every use.** When a value
  can come from two sources or a behavior has two forms (a filesystem's UUID
  or the mount-point-plus-fsid fallback; relatime or noatime; a kernel
  capability present or absent), build one object once from whichever
  applies and give the rest of the code a single interface; never branch on
  the variant at each use site. In the tree: `Context::atime` is an
  `AtimePolicy` chosen once from the mount options (`context.h`), and the
  read path asks the policy, it does not re-read the options; the Phase 14
  source identity will be one object built at start-up from the UUID or the
  fallback.
- <a id="rule-branching-discouraged"></a>
  **Branching is discouraged, not forbidden**: sometimes a branch is
  necessary. Every branch is another path to understand and to test
  separately, so look for the shape that needs none before writing one:
  - **Inject dependencies and use small fakes** instead of test-only
    conditionals: never `if (!in_test) talk_to_db()`. Production has zero
    test-only branches (`AGENTS.md`: fakes, not mocks; no code path exists
    only so a test can run outside the guest; the tests section, "Fakes, not
    mocks" and the 25.4 rules). `Context::clock` is an `absl::Clock *`: the
    real clock in production, a fake in a test, and no code asks which.
  - **Use the numeric or structural properties of values** so the absent or
    "off" case needs no test: `int num_foos = 0` rather than
    `optional<int>` when zero is the right absent value (it is not always:
    say so when zero means something else); `options.quota = INT_MAX` to turn
    a quota off with no `if` anywhere; an empty set that every loop handles
    for free; a no-op implementation of an interface instead of a null
    check: `Context::events` is `&NoProtocolEvents()` (every method does
    nothing) in production, so no call site tests it for null.
  - **A table over an if-chain** where a table fits (the `SWAPS` and
    `REPLACEMENTS` dictionaries of `tools/mutation/operators.py`), and one
    object built once over variants (the first rule).
- `Status` returns with `RETURN_IF_ERROR` are the normal shape of error
  handling and are not what this rule is about (section 1.6).
- <a id="rule-one-way-to-do-each-thing"></a>
  **One way to do each thing** (russ, 2026-10-10, after a duplicate mechanism
  was found in backing.cc's xattr writes, which kept a `/proc` reopen beside
  the path form that already served every file type). When a change adds a
  mechanism (a second way to reach an object, a second code path for a case),
  ask whether it subsumes an existing one. If it does, remove the old one in
  the same change; if you leave both, say why in your report. A reviewer asks
  of every diff: after it, is there still one way to do each thing it
  touches? A new mechanism that subsumes an older one, left in place, is a
  finding.

<a id="rule-reachable-cause"></a>
### 1.10a Every branch names its reachable cause; no code for the impossible

russ, 2026-10-10, on `GetGroups`'s "another thread cannot change ours, but
be exact anyway" retry: "The loop in this method is obviously wrong and the
comment even says so ... it's unnecessary code, and writing unnecessary
code causes unnecessary cognitive overhead in comprehension of the code."

- **A branch exists for an input or event the author can name.** Every
  `if`, `else`, `continue`, early return and error path handles a case
  that some concrete input, syscall answer or concurrent event reaches, and
  where that is not obvious the comment says which. Code for a case that
  cannot happen is not defensive; it is false documentation that every
  reader must disprove for themselves. Delete it. If the impossibility is
  an invariant worth asserting, assert it: a `RET_CHECK` that names the
  invariant reports a violation as the bug it is, instead of handling it
  as if it were expected (section 1.6; never a crash, docs/style.md
  "No intentional crashes").
- **A confession in a comment marks a defect.** "Cannot happen", "can't
  happen", "shouldn't happen", "just in case", "be exact anyway",
  "defensive", "paranoia", "for safety" next to a branch mean the author
  knew the branch was unreachable and wrote it anyway. Mechanically:
  `tools/repo_shape.py` refuses those phrases in comments of production
  files (`dcfs/*.cc`, `dcfs/*.h`, `tools/*.cc`) outside an allowlist that
  only shrinks (plan step 25.13).
- **A surviving mutant is unnecessary code or a missing test, and either
  blocks the merge.** The per-push mutation job (`mutation-changed`,
  26.5b/26.5d) deletes and flips the code a push touches; a mutant that no
  test kills is, from 25.13 on, a failure of that job, not a summary line.
  It is resolved by a test that kills it, by deleting the code, or by an
  entry in `tools/mutation/equivalent.txt` with a reason (the existing
  mechanism for mutants that change no behaviour). An unreachable branch
  is exactly a mutant that survives forever, so this is the check that
  finds what nobody noticed.
- **Reviewers ask the reachability question.** For every branch in a diff,
  name the input that reaches it; a branch the reviewer cannot reach is a
  finding, whatever the comment says.

<a id="rule-no-timers"></a>
### 1.11 No timers

russ, 2026-10-09, on the restart race: "I don't like timers in our code.
They're necessary sometimes ... Timers are inherently brittle. If things are
slow, the system breaks. This system should work on everything ranging from an
idle 256 core supercomputer to a 1 core raspberry pi under 40 loadavg."

- **Wait on the event, and let the caller cancel.** To wait for another
  process, the kernel or a filesystem, block on what signals the change: a
  `pidfd` for a process's exit, a lock (`flock`, which the kernel releases
  when its holder dies), a `read` or `poll` with no timeout, an inotify watch.
  The wait ends when the thing happens or when the caller cancels it (a signal:
  Ctrl-C, systemd killing the helper); it never ends because a number of
  seconds went by. A slow machine then makes everything slower and nothing
  wrong.
- **A timeout is permitted only where the thing waited for cannot signal**, and
  then it is named and justified in a comment: say what cannot signal and what
  the duration is a bound on. In the daemon each use is an `allow` line of
  `tools/banned_symbols.txt` that names it.
- **Mechanically:** `tools/banned_symbols.txt` bans `sleep`, `usleep`,
  `nanosleep`, `clock_nanosleep`, `alarm`, `timer_create`, `timerfd_create`,
  `sqlite3_busy_timeout` and `sqlite3_busy_handler` in the shipped binary
  (`//tools:banned_symbols_test`). A SQLite lock that is not free is an
  immediate, clear error: one daemon owns a cache database (the `flock`
  `main.cc` takes), so a conflict is that check or a bug, never something to
  retry. `tools/repo_shape.py` refuses a bare `sleep` in a `test/qemu/guest`
  script (`//tools:repo_shape_test`), except `justified_sleep` in `lib.sh`
  for a test whose subject is time itself, and the ones still listed in
  `tools/repo_shape_sleeps.txt`, a list that only shrinks (plan step 6.5
  removes them). A guest script waits for a process with `wait`, a fifo read, a
  lock (`flock FILE true`) or a pidfd, not a loop of `sleep 0.1`.

<a id="rule-anything-goes-while-working"></a>
**While working, anything goes; what is submitted obeys the rules** (russ,
2026-10-11: "timers _are_ allowed at all times while working on code.
_Submitted_ code must avoid them per our current rules, but _unsubmitted_
code can do arbitrary hacks"). A `sleep` to see whether a race is timing,
a retry loop to reproduce, a `CHECK` to find a state, a printf: fine in a
working tree, in a scratch branch, in a measurement. None of it lands:
the mechanical checks (banned symbols, repo_shape, the matchers) refuse
them in a commit, and a commit that carries one is a step not done.
"Anything" means any *code shape* in the working tree, not any *action*:
the operating rules stand at all times (russ, 2026-10-11, "I don't want
an agent doing like `rm -rf /`"): nothing destructive outside the lane,
nothing to Docker, no pushing, no working around a permission denial,
run Bazel with /dev/kvm access (without it the tests run slowly under TCG), no edits outside the checkout, no background
polling loops, and no hack that could escape the guest or the lane (a
timer in a guest script is fine; a script that deletes host directories
is not, submitted or not).
- <a id="rule-timers-host-tools"></a>
  **No blanket exemption for host-side tools** (orchestrator's ruling,
  2026-10-16, from the first per-step style review): the rule applies to
  scripts and tools under `tools/` too; a poll there passes the same
  "cannot signal" test, with the comment saying what cannot signal and what
  the interval bounds. Example: `tools/agents/gemini_watchdog.py` polls
  because a stall is the absence of activity, which no event reports.

<a id="rule-no-retry-loops"></a>
### 1.12 No retry loops

russ, 2026-10-10: "no retry loops. I understand they may sometimes be
necessary, but if you think one is necessary, come to me."

- **An operation that failed is reported, not tried again.** A retry loop
  (an attempt counter, "try again on EAGAIN/EINTR/EBUSY/ERANGE", a wrapper
  that repeats a syscall or a transaction until it succeeds) hides the
  cause of the failure, turns a bug into a slowdown, and is the no-timers
  rule (1.11) in another shape: a retry budget is a timer counted in attempts
  instead of seconds. Prefer waiting on the event that makes a second attempt
  succeed (a lock, a `wait`, a read with no timeout), reporting the failure
  with the errno the kernel should see (`EAGAIN` once, `EINTR` once), or a
  design in which the first attempt cannot fail that way.
- **A retry loop is added only with russ's approval, case by case.** Say what
  fails, why it cannot be waited on and what bounds the loop; record the
  approval in a comment at the loop that names it ("retry loop approved,
  russ, YYYY-MM-DD: ...") and in `docs/plan/log.md`. The same holds for a
  loop proposed by a reviewer or an agent: the agent stops and reports, it
  does not add one.
- <a id="rule-no-statistics-on-the-knowable"></a>
  **No statistical methods on things which can be known definitively**
  (russ, 2026-10-23). The rules above hold because what a loop retries
  around is knowable: the kernel's behaviour is in its source, SQLite's in its
  documentation and code, so the event to wait on can be found and the loop
  replaced. Where a system documents nothing and publishes no source (a
  hosted service's undocumented quota, such as OpenCode Go's usage caps),
  its behaviour can only be learned from observation, and a statistical
  method (probing until refused, then exponential backoff) is the right
  tool, not a defect. russ, 2026-10-23: "Because Go does not document its
  behavior, and we don't have its source, we're forced to use statistical
  methods instead." Before using one, check that the behaviour really is
  unknowable (no documentation, no source, no authoritative model); say
  so at the loop with its source; keep it out of dcfs itself, whose
  dependencies are all knowable. And settle fixed facts ahead of time,
  read varying facts at the moment of use, and probe only what has no
  authoritative source (russ, 2026-10-23). A fact is fixed when it cannot
  change over time or across paths, objects or calls (a kernel's
  behaviour for a given call, recorded once as the kernel-facts tests
  do); settle it once and act on it, eliding calls it says will fail,
  which matters most when each call is slow. A fact assumed fixed is only
  as durable as its test (russ, 2026-10-23: "if you think that X cannot
  change in the kernel, that's a kernel fact that needs a test"): pin it
  with a test that fails when it stops holding, a kernel fact in
  `kernel_facts_test`, a library's in that library's tests here. A fact that varies (a
  quota, a capability that differs between submounts) is not cached, but
  an authoritative reading just before acting (a usage meter, a query)
  still beats finding the limit by hitting it.
- **Contention between our own threads is a mutex or unbounded optimistic
  retry, never a bounded one.** russ, 2026-10-10: "We'll either use mutexes
  or infinitely retry (e.g. optimistic locking with rollback). As a general
  pattern, optimistic locking with rollback is allowed, but it must be
  unbounded in retries and we have to be certain that another thread is
  making progress (e.g. via the TLA+ model) to unblock the retrying thread."
  So: a loop that re-reads, re-validates and tries again has no attempt
  counter and no EAGAIN fallback; it ends when it succeeds. What makes that
  safe is a progress argument: the thread whose change invalidated ours
  finishes in a bounded number of its own steps, so our next attempt sees a
  settled state. That argument is a liveness property of the model
  (`formal/`), checked by TLC with the fairness the code provides, and the
  loop's comment names it. Without such an argument, use a mutex (wait on
  the other thread's completion) instead. A bounded retry is the worst of
  both: it fails under load exactly where it was meant to help.
- **Each FUSE operation keeps the backing's contract, and a choice the
  contract leaves open gets the most useful answer** (russ, 2026-10-10 and
  2026-10-17): moved to `docs/design.md`, "Behave like the backing, only
  faster".
- **Not retry loops:** restarting a syscall the kernel asked to restart
  (`EINTR` when the caller has not cancelled); the kernel's own revalidation
  retry of a failed open; an application retrying a request dcfs answered
  `EAGAIN` (that is the client's choice); a test that repeats an operation
  because repetition is its subject.
- **Existing loops** are listed in `docs/plan/notes/retry-loops-2026-10-10.md`
  for russ's ruling; the list only shrinks.

<a id="rule-rely-on-defaults"></a>
### 1.13 Rely on library defaults, and test the ones we rely on

- **Rely on a library default rather than restating it in production
  code.** A test asserts every default dcfs relies on, so a library change
  that flips one fails a test (russ, 2026-10-18: "Rely on defaults, but
  test that our relied-upon defaults are true. That way prod code is
  minimized while still having protections.").

## 2. Tests

- <a id="rule-test-first"></a>
  **Test first.** Write the test, run it on the unchanged code, quote the
  failure in the commit message, then fix. Never weaken a test to make it
  faster or pass (`AGENTS.md`).
- <a id="rule-test-comments"></a>
  **A test comment does not start with its step number.** The test name
  states the behavior and the commit names the step (russ, 2026-10-17).
  Existing prefixes go when the test is touched.
- **Test against the minimum supported kernel.** See
  [design](/docs/design.md#rule-test-minimum-kernel).
- <a id="rule-tests-in-qemu"></a>
  **Every test of dcfs runs in a QEMU guest as root**: `qemu_cc_test` for
  GoogleTest binaries, `qemu_test`/`qemu_test_matrix` for guest scripts
  (`test/qemu/README.md`). Host-side tests need neither root nor a kernel
  (Python, shell smoke tests of pinned tools, TLC, `//tools:format_test`).
- **Suite-wide state.** State that tests read is a static
  `absl::NoDestructor<State>` reached through a function. A resource no test
  reads (a mount that only has to exist) is a `::testing::Environment`.
  Neither uses a raw `new` pointer (orchestrator ruling, 2026-10-18, from the
  25.34 round-2 style review).
- <a id="rule-googletest"></a>
  **GoogleTest.** `TEST_F(<Subject>Test, ...)` with a fixture (220 of 299
  tests; plain `TEST` 79); a `PascalCase` sentence for the behavior
  (`RecycledInodeNumberGetsANewRow`). No `DISABLED_` (0 uses): fix or
  delete. Check with matchers and `EXPECT_*` (the next three bullets).
  `GTEST_SKIP() << reason` when the guest filesystem lacks a capability (23
  uses).
- <a id="rule-extend-or-new-test"></a>
  **Extend an existing test or write a new one.** The cost model: a guest
  boot plus setup is the expensive unit, an assertion is free, a harness
  test without a fresh mount is cheap. So write a *new* test when the
  behavior is new (an operation, a failure mode, an invariant) or the setup
  differs (fixture state, fault injection, mount options, a guest image);
  its name states the behavior. *Extend* an existing test when the gap is an
  unasserted consequence of a scenario it already runs (most mutation
  survivors are this): `ReleaseReportsWhetherTheOpenCouldWrite` checks the
  `kReleased` argument of three releases in one scenario, and a fourth
  consequence of those releases is another expectation there, not another
  test. In a guest script that is another `TEST <name>` check of the same
  scenario (`check_cold` in `write.sh` adds a `-mnt` check to a scenario
  that is already mounted), never another boot. What limits extending is
  debuggability: a failure must say what broke from the test's name plus the
  expectation's message, so an added expectation carries a matcher or a
  message that names the property, and unrelated scenarios never share a
  test.
- **`EXPECT_*`, not `ASSERT_*`**, unless continuing would use an invalid
  value or make the later checks meaningless: `ASSERT_OK_AND_ASSIGN(InodeId
  f, Id("f"))` for a value the test goes on to use, and `ASSERT_EQ(ro.error,
  0)` on the opens whose handles every later line releases. Everything else
  (`EXPECT_EQ(Release(f, ro_fh).error, 0)` and the lines after it) is
  `EXPECT_*`, so that one failure does not hide the next. (Today
  `ASSERT_THAT` is used about as often as `EXPECT_THAT` (854 and 860):
  conversion of the existing tests is 7.5/7.5b.)
- <a id="rule-matchers-over-booleans"></a>
  **Matchers over booleans.** `EXPECT_THAT(value, Matcher)` with gMock
  (`Contains`, `ElementsAre`, `UnorderedElementsAre`, `HasSubstr`, `Field`,
  `Property`, `Pointee`) and the status matchers `IsOk()`, `IsOkAndHolds(m)`
  and `StatusIs(code, message_matcher)`, over `EXPECT_TRUE`/`EXPECT_EQ` on a
  computed boolean or a hand-formatted string, because the failure prints
  the whole value and the expectation: `EXPECT_THAT(LinkDentry(ctx_, dir,
  "s", old.id), IsOk())` shows the status and its message,
  `EXPECT_TRUE(s.ok())` shows `false`. The status matchers exist today:
  `absl/status/status_matchers.h` (21 files include it; `IsOk()`,
  `IsOkAndHolds` and `StatusIs` are used about 900, 460 and 130 times) and
  `dcfs/testonly/assert_ok_and_assign.h`, which adds `ASSERT_OK_AND_ASSIGN`
  (the pinned Abseil has none). Three `EXPECT_TRUE(x.ok())` remain, for 7.5
  to convert. Shell guest tests do the same by hand: a FAIL line prints the
  observed and the expected value (`fail "$1-mnt" "backing reads: vdb $b_vdb
  -> $a_vdb"` in `check_cold`).
- **A debug or log string is tested for its important fields, never
  against a hard-coded whole.** One substring (or regex) per field the
  reader of the string depends on: for a file handle's `ToString`, the
  filesystem uuid, the subvolume, the handle type and the handle bytes; for
  a node's, the node id, the generation and the handle length. Neither the
  separators between them nor the order is part of the contract, so a
  reformatting that keeps every field does not break the test, and a field
  that goes missing does (`FileHandleValueTest.ToStringHasEveryField`). A
  string that is a format other code parses (a wire or database key) is a
  different thing, and its exact bytes are tested.
- <a id="rule-fakes-not-mocks"></a>
  **Fakes, not mocks**: no `MOCK_METHOD` (0 uses; matchers are fine). A
  dependency is injected and a small fake stands in (`ProtocolEvents`,
  `FakeChannel` in `fuse_request_channel_test.cc`). Syscall faults are
  link-time `-Wl,--wrap=<symbol>` fakes in a test target of their own, so
  the wrap affects no other test (`dcfs/BUILD.bazel:225-246`).
- <a id="rule-test-helper-structs"></a>
  **A test helper does not reuse a production struct** whose extra fields it
  would silently ignore (`guest.h`'s `Identity` is not `dcfs::Credentials`;
  orchestrator ruling, 2026-10-18, from the 25.34 round-2 style review).
- **The forged-request harness** (`dir_cache_fs_test.cc`,
  `fuse_request_channel_test.cc`): a real libfuse session with
  `fuse_session_custom_io()` fed hand-built requests through
  `fuse_session_process_buf()`: a real `FuseRequest`, no kernel mount. Use
  it for request-layer behavior and the interleavings coroutines will
  produce.
- **Guest scripts** (`test/qemu/guest/*.sh`, section 4): one line per check,
  `TEST <name> PASS`, `TEST <name> FAIL (<why>)` or `TEST <name> SKIP
  (<why>)` (`lib.sh:17-19`; names lower case with hyphens: 768 vs 0
  underscores); a FAIL sets `FAILED=1`; the script ends `exit "$FAILED"`.
  There is no `DISABLED` state. Shared helpers are in `lib.sh`
  (`start_daemon`, `restart_daemon`, `drop_caches_quiesced`,
  `backing_fstype`, `sectors_read`). "Served from the cache" is checked by
  dropping every kernel cache and comparing the backing device's sectors
  read before and after (`check_cold`, `write.sh:101`; `warm-metadata-vdb`
  in `copy.sh`). A test about filesystem-dependent behavior is a
  `qemu_test_matrix` (ext4, xfs, btrfs) and branches on `backing_fstype`
  only for a genuine per-filesystem difference.
- <a id="rule-test-tiers"></a>
  **Tiers**: Bazel `size`. `small` (about a minute in all,
  `--config=fast`), `medium` (`--config=presubmit`), `large`/`enormous`
  (CI). Every test declares `size` and `timeout` (the QEMU macros refuse a
  missing one); pick the tier from the measured duration. The soak test is
  `manual`.
- <a id="rule-shard-count"></a>
  **Shard with Bazel's `shard_count`** (russ, 2026-10-18, step 5.12). Prefer
  `shard_count` for googletest tests (Bazel sets `TEST_TOTAL_SHARDS` and
  `TEST_SHARD_INDEX`; googletest splits its cases). A guest test's QEMU
  runner forwards both variables and touches `TEST_SHARD_STATUS_FILE`;
  pjdfstest splits its file list by the same variables. TLC configurations
  cannot shard (12.25), and the style checks are build actions parallelized
  by `--jobs`, not `shard_count`.
- <a id="rule-kernel-facts-weekly"></a>
  **The kernel-facts pins test the kernel, not dcfs** (russ, 2026-10-18,
  steps 17.6 and 17.6b). `kernel_facts_test` runs only in the weekly
  workflow, never in the fast, presubmit or per-push tiers.
- <a id="rule-kernel-invariants-pinned"></a>
  **Every kernel invariant dcfs relies on is pinned by a test** (russ,
  2026-10-18: "For this and everything else that we're relying on kernel
  invariants like this, add a test. I think we have a CI stage for
  kernel-invariant properties like this? (it's where O_DIRECT and inotify are
  tested)"). A cited kernel invariant that lets dcfs skip work or decide a
  result is pinned by a native `kernel_facts_test` case citing `path:line`
  (Linux v7.3-rc7). The weekly job (`rule-kernel-facts-weekly`) runs these, so
  a kernel change surfaces there. Step 25.46 audits the existing reliances.
- <a id="rule-load-agnostic-tests"></a>
  **A test's verdict does not depend on host load or speed** (russ,
  2026-10-17: "in general for all our tests I'm interested in them being
  load-agnostic"). It counts events (syscalls, requests, I/O operations,
  instructions retired), waits on events (`wait`, a pidfd, `testutil waitline`,
  `waitmount`, `waitpath` or `waitexit`, a lock, a fifo read), and uses time
  only as a hang guard that the harness sizes (`run-qemu.sh`'s allowance from
  the target's budgets, Bazel's `timeout`): a guard that fires says the test
  hung, never that it was slow. Not a verdict: a duration or a CPU time
  compared with a bound, a `sleep` that stands in for an event (1.11), a
  window of a fixed length the operations must fit in. A budget that cannot
  be held on a loaded host (CPU time) is not held on a run `run-qemu.sh` marks
  load-starved; it prints the number and says so
  (`test/qemu/README.md`, "Load starvation"). A test whose subject is time
  itself (a clock that must pass a second boundary, an interval that must
  elapse) may wait for time to pass, as `justified_sleep` says why; only a
  lower bound that load can lengthen and never shorten. The wall-clock
  allowance `run-qemu.sh` derives from a target's budgets stays as the hang
  guard until the tests that need it are replaced by ones that do not depend
  on load (russ, 2026-10-17: "Keep it until we replace with non-load-sensitive
  tests."). A target's budget lines are re-measured together or not at all,
  with one run count in the section header of the budget file (russ,
  2026-10-17: "Agreed"). The census of the tests that still break this is
  `docs/plan/notes/load-agnostic-tests-2026-10-17.md`.
- <a id="rule-never-lower-coverage"></a>
  New code arrives covered, error paths included (from phase 7/8).
  **Never lower the coverage baseline** (russ, 2026-10-11: "You must not lower
  the coverage baseline. That's why it exists. Only ever increase it."). CI
  fails if total coverage drops. A change that would drop coverage adds tests to
  keep or raise the baseline, never lowers `dcfs/coverage_baseline.txt`.
- <a id="rule-ported-test-names"></a>
  **A test ported from a script takes a behavior sentence as its name**, like
  any test (orchestrator ruling, 2026-10-18); the script's check name may
  appear in a comment.

## 3. Bazel

- <a id="rule-bazel-style"></a>
  Bazel's BUILD style guide, as buildifier enforces it (1.1). BUILD, .bzl and
  .bazelrc lines are wrapped at 80 columns (repo_shape long_lines; buildifier
  does not wrap them).
- <a id="rule-everything-through-bazel"></a>
  **Everything goes through Bazel.** Every build step, tool, image and test
  is a Bazel target with declared inputs; nothing is built or run by a
  script outside the graph. That is what makes Bazel's caching of builds and
  test results sound, locally and in CI (the restored disk cache lets
  unchanged tests count as passed, and there is no periodic forced rerun:
  flake hunting is a targeted `--runs_per_test` on the changed tests).
  Lanes run Bazel with `--config=agent` from their user.bazelrc, so agents
  see only warnings, errors and failing tests, plus the exit status.
  Shut down Bazel servers you started in temporary worktrees when you are
  done with them.
- Targets are `snake_case` after the file stem (`metadata_cache`,
  `metadata_cache_test`); a matrix test generates `<name>_ext4`, `_xfs`,
  `_btrfs`. Load rules explicitly (`dcfs/BUILD.bazel:1-3`). `testonly = 1`
  on test-only libraries.
- Comment a target when its name and attributes do not say why it exists
  (about 64 of 149 targets have a comment). Always
  comment a non-obvious flag (`copts = ["-O2"]`, `dcfs/BUILD.bazel:119-121`),
  a `-Wl,--wrap`, and a list shared by several targets (`MAIN_DEPS`). An
  obvious `cc_library` needs none; a comment names no plan step
  ([1.9](#rule-no-step-numbers-in-comments)).
- Dependency lists: one per line, sorted (`:local`, `//`, `@`), elements
  indented 4 spaces (buildifier, enforced by `//tools:format_test`).
- <a id="rule-third-party-by-bazel"></a>
  `third_party/<name>/` holds only what we write for a pin (BUILD overlay,
  patches, config, lock files) and a `README.md` with a "Pin" section
  (version, URL, sha256, how the sha256 was obtained, date) and an
  "Updating the pin" procedure (`third_party/tlaplus/README.md`).
  Third-party code is fetched by Bazel: the Bazel Central Registry
  (`bazel_dep`), else `http_archive`/`http_file` with a sha256.
  The exception is Alpine's packages (Phase 24), which have no sha256 and no
  Pin section: they are pinned to a stable release branch and verified by
  Alpine's signatures, and `third_party/alpine/README.md` says how.
- <a id="rule-no-binary-blobs"></a>
  **No binary blobs in the repository without russ's permission** (russ,
  2026-10-21: "no binary blobs in the repository without my permission").
  A binary cannot be reviewed as a diff, carries content and a licence
  nobody has read, and stays in history forever. An external artifact comes
  in as a pinned Bazel external (sha256-checked, or for an Alpine package
  signature-checked, as `rule-third-party-by-bazel` says), not as a file.
  "Binary" is git's own classification: `git ls-files --eol` shows
  `i/-text` for the index side. Every such tracked file is listed in
  `tools/approved_binaries.txt` (path, approver and date, reason), and
  `tools/repo_shape.py` fails on a binary that is not listed and on a row
  whose file is gone or no longer binary (step 25.86).
- <a id="rule-carried-third-party"></a>
  Unmodified third-party code we carry copies of (like `fhtest.c`) is exempt
  from all of our rules. If we modify it at all, all of it must be changed to
  match our rules, including TDD testing (russ, 2026-10-19: "unmodified
  third-party code we carry copies of (like fhtest.c) is exempt from all of
  our rules. However, if we need to modify the code at all, it must all be
  changed to match our rules (including TDD testing!!!!)."). Each carried copy
  is a row of `tools/carried_copies.txt` with its upstream source, pin, sha256
  and whether it is modified, and so is every `.c` file of ours under
  `tools/` and `test/qemu/` and every `.c`, `.cc` and `.h` file under
  `third_party/`. `tools/repo_shape.py`
  fails on one with no row and on an `unmodified` copy whose sha256 is not
  the recorded one; `format.py` and the SPDX check skip the `unmodified`
  copies and read the rest. To change a copy, mark its row `modified` in the
  same commit: it is then ours, test first, with every check (plan 25.63).
- `MODULE.bazel`: a comment above a pin says what it is for and where its
  README is (7 of 13 `http_archive`s, 4 of 14 `bazel_dep`s; the others are
  self-evident). `MODULE.bazel.lock` is never rewritten silently
  (`--lockfile_mode=error`). `.bazelrc` flags carry the reason.

## 4. Shell

<a id="rule-cpp-over-shell"></a>
**Minimize shell; new tools are C++** (russ, 2026-10-11: "We've got
quite a few tools written in shell. I'd prefer they be in C++ since we
don't have good style or tooling built around shell code. You don't have
to ban shell, but let's minimize its use."). Today the tree holds about
26,000 lines of shell against 11,000 of Python, most of it the QEMU
guest test scripts (113 files under test/qemu) and the host-side
`sh_test`s. The rule: a new tool, test or check is written in C++ (a
`cc_binary`/`cc_test`, with the style checks, clang-tidy, the matchers
and coverage that shell will never have); shell is for what must be
shell (the guest's `init` before anything else exists, a CI job's
thin wrapper that invokes Bazel, a one-line `genrule` command) and is
kept to the minimum that does that. Existing shell is converted as it is
touched, and in bulk by 26.18 (the guest tests as googletest binaries
with structured output) and its host-side counterpart for the
`sh_test`s. Python remains for build-graph tooling that reads and writes
text (repo_shape, sbom, the style checks' comparison), where C++ would
add more than it checks; russ's preference between Python and C++ there
is still C++ where a tool grows past a page.


Google's shell guide applies: bash, 2-space indent (no tabs), `[[ ]]`,
`local`, `lower_snake` functions, `UPPER_SNAKE` constants, a file header
comment, `$(...)`, quoted expansions, and a `main` function in a script that
defines any other function. shfmt enforces the layout:
`shfmt -i 2 -ci -bn` (2 spaces, indented `case` alternatives, a pipe or
`&&` that wraps starts the next line, as the guide's pipeline and `case`
sections show; check the flags against the guide's examples when 7.6 pins
shfmt), run by `//tools:format_test`; shellcheck is pinned in the same step
(7.6). The two-space indent applies to guest scripts too, with no "match the
file" exception (russ, 2026-10-17: "the Google Shell Style Guide says two
spaces."). A tab-indented file is converted, in one commit, by
`shfmt -i 2` in 7.6b. Our additions and narrowings:
- <a id="rule-host-scripts-bash"></a>
  **Host-side scripts are bash**: `#!/bin/bash`, then `set -euo pipefail`
  (our narrowing; the guide only says to use `set` flags sparingly). 8 do
  today (`.github/ci/*`, `formal/trace_validate.sh`,
  `third_party/alpine/tools_test.sh`, `third_party/alpine/busybox_test.sh`).
  Lines are wrapped at 80 columns.
- <a id="rule-guest-scripts-busybox-sh"></a>
  **One documented deviation: scripts that run inside the busybox guest**
  (`test/qemu/guest/*`, `guest/init`) are POSIX `sh` (`#!/bin/sh`: no
  `[[`, arrays, `local` or `function`; `[ ]`, `$(...)`), because the guest
  has no bash. They still follow the guide's layout, naming and quoting, and
  wrap lines at 80 columns. Revisit when the Alpine work (phase 24) can put
  bash in the guest.
- **Guest test scripts do not use `set -e`**: a failed check is a `TEST ...
  FAIL` line and the script goes on. They set `FAILED=0`, source `lib.sh`,
  `trap cleanup EXIT` (dumping the daemon log when something failed) and
  `exit "$FAILED"`. The line protocol is in section 2.
- **Length.** The guide says a script over 100 lines should be rewritten in a
  structured language. 37 scripts are over 100 lines (27 guest, 10 host;
  the guest scripts total 8,418 lines). russ accepted shell for guest tests
  (2026-10-07): they stay, with shared helpers in `lib.sh` instead of
  copies (C15). New host-side tooling over 100 lines is Python (section 5).
- **C++ over shell, with two allowances** (russ, 2026-10-17: shell has little
  tooling and weak style enforcement, "we can do it in C++ with only a few
  helper functions just fine ... and harder-to-measure things like style are
  better developed in C++"). Host Python tools stay Python (russ agreed,
  2026-10-17). A C++ test helper may shell out (`system("mount a b")`) where
  that is significantly simpler: "Don't overcomplicate it too much." The
  full port of the guest scripts is a later phase, timed at the
  orchestrator's choice.
- A comment right after the shebang says what the script does and how it
  runs (63 of 63 scripts). Check names are lower case with hyphens. The zsh
  caveats belong in `docs/plan/process.md` ('zsh with noclobber'), not
  scripts.
- **A guest script converts to `shfmt -i 2` in its own style** (orchestrator
  ruling, 2026-10-18): the conversion is committed before new lines are added
  to the script, and no new line is tab-indented. The conversion is a
  mechanical reformat (1.1): its commit uses the `style:` prefix and is listed
  in `.git-blame-ignore-revs`.
- <a id="rule-new-guest-script-thin-glue"></a>
  **A new guest script is thin glue** (orchestrator ruling, 2026-10-18, from
  the 17.6 style review): it sources `lib.sh`, uses its helpers, defines no
  functions and ends by running one C++ binary. Until 25.34's helpers land,
  that binary may go in the shared initramfs; afterwards it moves to its own
  `qemu_cc_test`.
- <a id="rule-guest-scripts-used"></a>
  **Every guest script is used** (step 26.13, commit 218891b8): each
  `test/qemu/guest/*.sh` is the `guest_script` of a test in
  `test/qemu/BUILD.bazel` (a `%s` template counts), is sourced by another
  guest script (a helper library), or is one of the named helpers in the
  exception list of `tools/repo_shape.py`'s docstring (`lib.sh`,
  `pjdfstest_lib.sh`, `init`, `systemd_install.sh`, `systemd_run.sh`). A
  script that no test runs checks nothing and rots; `//tools:repo_shape_test`
  refuses it.
- <a id="rule-disabled-checks-listed"></a>
  **A disabled guest check is a documented limitation** (step 26.13, commit
  218891b8): every `disabled NAME ...` check of the guest scripts is named
  as `DISABLED_NAME` in the Limitations section of `README.md`, so a gap
  that a user can meet is never only in a test script.
  `//tools:repo_shape_test` refuses a disabled check that README.md does not
  name.

<a id="rule-python-style"></a>
## 5. Python

- Google Python Style Guide, 80 columns; a formatter pinned through Bazel
  joins `//tools:format_test` in phase 7. Python is host-side tooling and
  tests, 13 files: `tools/sbom/` (2), `tools/man/` (1), `man/` (2),
  `third_party/alpine/` (2: `apk.py`, `signature_test.py`),
  `third_party/debian/scripts/` (3: `mkrootfs.py` and its two tests),
  `third_party/linux/kernel_config_test.py` and `test/qemu/scripts/`
  (`mkmodules.py` and its test). Python 3.12 from the hermetic
  `rules_python` toolchain, standard library only.
- A module docstring says what the file does and its plan step
  (`tools/sbom/sbom.py:1`); `argparse` for a command line; `main(argv)`
  returns the exit code, called as `sys.exit(main(sys.argv[1:]))`.
- Tests are `unittest` classes in `<name>_test.py`, built as `py_test` with
  an explicit `size`, data passed as `$(location ...)` arguments
  (`tools/sbom/BUILD.bazel`). They run on the host.
- **Tests inject the environment and the clock as parameters**
  (orchestrator's ruling, 2026-10-16): `def f(environ=os.environ)`, a
  `now` argument; `mock.patch` only for what cannot be injected (the
  injection rule of AGENTS.md).
- <a id="rule-host-tooling-has-style"></a>
  **Host tooling has a style, and it is reviewed; where the guides are
  silent, the reviewer decides instead of asking russ** (`tools/`,
  `.github/ci`, the harness scripts). russ, 2026-10-17: "I don't care at
  all about pure style questions in host tooling", and, correcting a
  reading of that as "no style": "Just because I don't care about style in
  tools doesn't mean you shouldn't. I want *some* style. I just don't care
  what it is. That's why I adopted the Google shell style guide!" So the
  Google Python and Shell guides and this section apply to host tools as
  to everything else, and reviewers check them. A question the guides do
  not settle is decided by the reviewer, consistently with the code around
  it, and recorded here if it will recur; it is not put to russ. The
  exception is C++ in tools, tests and harnesses: russ, 2026-10-17, "I
  don't care about style in tools *except* for C++. Because C++ style
  applies to our entire C++ codebase, if there's a style question it might
  benefit our prod code too!" A C++ style question the guides leave open
  goes to russ wherever the code lives.
  Correctness rules apply as always: a Claude Code hook always exits 0,
  for instance.
- **Reviewer decisions from step 25.32:**
  - **`tempfile.TemporaryDirectory` with cleanup** replaces `mkdtemp`: a test
    creates scratch trees with `tempfile.TemporaryDirectory()` and registers
    cleanup with `self.addCleanup(d.cleanup)`.
  - **`encoding="utf-8"` in every `open()`**: text file I/O states the encoding
    explicitly, for both reading and writing.
  - **`<name>_test.py`**: test filenames end with `_test.py`, never
    `test_<name>.py`.
  - **Prose scans read whole files**: tools scanning text or prose for
    citations or patterns read each file whole (`f.read()`) and compute line
    numbers with `text.count("\n", 0, m.start()) + 1`, so citations wrapped
    across a line break are checked.
  - **One `TotW #N` per cited tip**: citations of Abseil Tips of the Week use
    the canonical `TotW #N` form (bare `tips/N` is not accepted).

<a id="rule-tla-conventions"></a>
## 6. TLA+

`formal/README.md` ("Changing the model", "Trace validation") has the
conventions; follow it. In short: a protocol change edits the step in
`formal/dcfs.tla` that stands for the code and keeps its comment naming the
dcfs function; a fixed bug the model can express gets a `known_bugs/`
variant whose test expects the counterexample; a changed step gets its
protocol event (`dcfs/protocol_events.h`) and `Trace.tla` action;
`bazel test //formal/...` passes. Comments are boxed `(* ... *)` blocks
(`formal/dcfs.tla:1-20`).

## 7. Docs and commits

- <a id="rule-where-things-go"></a>
  **Where things go.** Decisions and reasons: `docs/design.md`. User-facing
  behavior and limitations: `README.md` (also the source of the `dcfs(8)`
  man page). Test usage: `test/qemu/README.md`. A pin: its
  `third_party/<name>/README.md`. Plan, log, status: `docs/plan/`. The
  implementing agent writes its own step's "As built" notes in that
  step's phase file; everything else in `docs/plan/` (status, log, other
  steps, ledger) is the orchestrator's or its bookkeeping clerk's, and an
  agent reports what else it needs.
- <a id="rule-prose-style"></a>
  **Prose.** Full sentences, plain and specific, no marketing; say what the
  program does and does not do. Measured numbers carry units, date and
  environment ("about 1 minute (KVM)", "released 2026-05-13; the latest
  stable release as of 2026-10-05"). A decision names its maker and date
  ("(russ, 2026-10-06)"). Headings are sentence case; a list item stating
  a rule may open with it in bold (`docs/design.md`, "Architecture and
  layering").
- <a id="rule-no-first-person-in-reference-docs"></a>
  **No first person in this guide and the reference docs.** A rule or a
  description says what the code, the tool or the repository does ("dcfs
  runs as root", "a function returns a Status"), not what "we" or "I" do or
  "our" tree has. The reference docs are the Markdown files directly under
  `docs/`; the plan, log and notes under `docs/plan/` and the indexes under
  `docs/rules/` are not. Words inside double quotes (russ's, quoted) and
  inside code are exempt. `tools/repo_shape.py` refuses a new line in the first
  person, except those counted in `tools/repo_shape_first_person.txt`, a list
  that only shrinks. Source: plan step 25.45 item 4, 2026-10-18 (the entry's
  words, not russ's).
- <a id="rule-markdown-style"></a>
  **Markdown follows Google's docguide**: ATX headings (`#`), one H1 per
  file, `-` bullets, 80-column wrap (tables, links and code excepted), no
  trailing whitespace, and fenced code blocks with the language declared
  (`bash`, `text`, `c++`, `python`, `starlark`; `text` for output). The tree
  already uses ATX only (0 setext), `-` only (0 `*`), no trailing
  whitespace and no tabs in 24 docs outside `docs/plan/`; D1, D2 are the
  rest.
- <a id="rule-commit-subject"></a>
  **Commit subject**: `N.M: area: what changed` for a plan step (`23.4:
  copy_file_range, the ioctl allowlist and O_TMPFILE`); `plan:`, `notes:`
  and `agents:` for orchestrator edits, notes and agent instructions, and
  `style:` for a mechanical reformat (1.1). No trailing period; about 72 columns (62 of 323 are longer).
- <a id="rule-commit-body"></a>
  **Commit body**: wrapped at 72, says why. A bug fix or behavior change
  quotes the failing-first run under a "Failing first" heading (about 30
  bodies), then the model and test results. It ends with the model's
  `Co-Authored-By` trailer naming the model that actually wrote the commit
  (russ, 2026-10-18): a Haiku clerk writes `Co-Authored-By: Claude Haiku 5.5
  <noreply@anthropic.com>`, a Sonnet implementer `Claude Sonnet 5.5`. The
  Opus line in older bodies is an example, not a default. (History: Opus
  5.5 x103, Sonnet 5 x90, Fable 5.1 x82, Sonnet 5.5 x34, Haiku 4.5 x5.)
  Never push.

<a id="rule-no-test-only-things"></a>
## 8. No test-only things in production code

russ, 2026-10-09: "don't add test-only things to prod code. If a test needs
a knob in the prod code, make that knob a real feature of the class /
method. There should be zero `// only use in tests` style comments." This is
stronger than `AGENTS.md`'s "test-only code never lives in production
files": a seam a test needs (an injected clock, an observer, a fault point,
a size limit) is designed, named and documented as a feature of the class,
with its production default, and nothing in production code says it exists
for tests.

- **The pattern.** Constructor injection of an interface that has a
  production implementation (`Context::clock`, `Context::interrupts`,
  `SessionLoop`'s callbacks); options with production defaults
  (`FillGuards::max_touched`); observers such as `ProtocolEvents`, whose
  default is a no-op that the daemon runs with and that the trace tests and
  the formal-verification builds replace. russ: "Some fakes are meant to be
  used in production (such as the no-op trace logger that we use in tests
  for formal verification)." A no-op default that production runs is the
  pattern, not a violation. Fault injection is link-time (`-Wl,--wrap`) and
  needs no seam at all.
- **The anti-pattern.** A method, flag, branch, accessor, friend or comment
  whose only reason is a test: `ErrnoNameTable()` (only tests read it; step
  25.7 removed it), a `...ForTest` or `..._for_test` name, "only in tests",
  "so that a test can". Describe a seam by what it does in production
  ("the bound trades memory against how often a prune happens"), never by
  who calls it.
- **Enforced** by `tools/repo_shape.py` (`no_test_only_comments`, run by
  `//tools:repo_shape_test` over `dcfs/` and `bench/` minus `*_test.cc` and
  `testonly/`): a comment that gives tests as the reason for code
  (`only in/for/by tests`, `for (the) tests`, `test-only`, `for testing`,
  `so (that) a test can`, `a test that`) or a `ForTest`/`_for_test` name
  fails the build. Sentences about the suite itself ("the test suite", "the
  testonly builds") pass. An allowlist entry (`TEST_REASON_ALLOWLIST`) needs
  a reason; there are none. The check cannot see a seam with a neutral
  name: the reviewer asks of every new knob "what does this do in
  production?".
- <a id="rule-no-test-peers"></a>
  **No test peers** (russ, 2026-10-09: "A test peer allows test code to
  reach into the private internals of a class. Don't do that."): no
  production class declares a `friend` of anything in a `testonly`
  namespace, and a test never reaches a private member. What a check or a
  test reads is a feature of the class: `DirCacheFS::bookkeeping()` hands
  the invariant checks' hooks an `events::Bookkeeping` view
  (`protocol_events.h`), and a test that needs a state the class never
  reaches edits a copy (`testonly::FakeBookkeeping`,
  `InvariantChecker::TamperBookkeeping`). `tools/repo_shape.py`
  (`no_testonly_friends`) fails the build on such a `friend`.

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
