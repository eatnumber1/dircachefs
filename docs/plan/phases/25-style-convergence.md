# Phase 25 — Style convergence

`docs/style.md` (russ, 2026-10-07) describes the rules; its Appendix A
counts the sites that break them, with a grep for each. This phase makes
the tree conform. No behavior changes: every step is refactoring under
the existing tests, and a step that finds a bug stops and reports it as
its own test-first step.

- 25.1 Errors and wrappers (after Phase 23 merges: same files). The eight
  `*ErrorBuilder()` helpers in `dcfs/status.h` (each returning
  `absl::StatusBuilder(kCode)` with the caller's `SourceLocation`), the 41
  `absl::XError(...)` constructors and 5 direct `StatusBuilder(kX)` sites
  converted (C1), the 5 `; ;` separators (C2), `absl::string_view`/
  `absl::optional` → `std::` (C5), capitalised messages (C6), the two
  `"open <path>"` messages (C8), the 8 raw libc calls outside
  `syscalls.cc` (C10: through `syscalls::`), the unused include (C14),
  `using namespace` in bench (C16). `syscalls.h` keeps only manpage-named
  thin wrappers: the six `*_opath`, `ReopenPathFd`, `fsuid`/`fsgid`,
  `GetInodeGeneration` move to helpers in `backing.cc` built on plain
  wrappers; `setgroups_thread` → `setgroups`; the retry loops (S2) move
  with their callers; `LogOpenFlags` + `AbslStringify` move out together
  as a hidden friend, namespace `dcfs` unchanged (S1-S3). `enum class`
  for the four nested `enum Kind`s (E1; `LookupResult::Kind` has ~130
  uses). `ASSERT_OK_AND_ASSIGN` once, in `dcfs/testonly/` (C7).
  `third_party/pjdfstest/README.md` (C12). Owner: dcfs-mechanical for the
  conversions, dcfs-implementer for the `syscalls.h` moves; review by
  dcfs-reviewer (the moves touch error paths).
- 25.1b (russ, 2026-10-07; same lane, after 25.1): every syscall in the
  tree goes through `syscalls.h`, tests, testonly, bench and tools
  included ("a firm rule": errors are handled there and become Status;
  russ found `::mkdir` in `dir_cache_fs_test.cc`; the guide's C10 count
  was production-only). A host-side `raw_syscalls_test` fails on any
  unqualified libc syscall call outside `syscalls.cc` (regex over the
  tracked C++; clang-tidy takes over in 7.5); every site converted. The
  one exception: `tools/fhtest.c` and `tools/testutil.c` are C programs
  for the guest and cannot use the C++ wrappers; they stay as they are
  (russ, 2026-10-07: fhtest.c is a hand-synced copy from
  fuse-generation-qemu, third-party; testutil.c stays C beside it).
- 25.2 Flat namespaces (after 25.1). `cache` (673 uses), `backing`
  (147), `events` (182), `internal` (9), `testonly` (4) fold into `dcfs`;
  only `dcfs::syscalls` and `dcfs::sqlite3` stay (russ, 2026-10-07),
  called as `syscalls::x` and `sqlite3::x`. `backing` does not get an
  exception (russ). Default: free functions in `dcfs`, renamed only
  where they clash (`ParentOf`, `SetXattr`, `RemoveXattr` exist in both
  `cache` and `backing`: give the three pairs distinguishing names, e.g.
  `BackingSetXattr`, and leave everything else as is). A wrapper class
  is allowed only if the clashes turn out to be more than those three
  and renaming reads worse (russ: "don't do the wrapper class unless it's
  needed"); say so in the commit if used. Naming keeps the layers apart: `syscalls::` wrappers
  carry their libc names (`setxattr`), everything else is CamelCase
  (`SetXattr`), so those never clash. `events` and `sqlite3`-adjacent
  names get a prefix only where a bare name is ambiguous. Owner:
  dcfs-implementer, mechanical renames with the compiler as the check;
  full presubmit after.
- Formatting, includes and Python line length (C3, C4, C11, C13, F1-F6,
  P1) are Phase 7.6/7.7 (pinned clang-format, buildifier, format_test,
  layering_check, misc-include-cleaner), not this phase: nothing is
  hand-formatted twice.
- Guest-script helper duplication (C15: `cleanup` ×25 into `lib.sh`) is
  a dcfs-mechanical step when a lane is idle; it touches every guest
  script, so after any open branch that edits them.

Done when: Appendix A of `docs/style.md` lists only the Phase 7 items,
and the guide's "Derived from the tree at" line is updated.

## 25.3 Logging levels and error messages (russ, 2026-10-08)

Make `--stderrthreshold`, `--minloglevel` and `--v` useful, with Abseil's
own semantics and nothing on top (`absl/log/log.h`; `LOG_EVERY_N`,
`LOG_EVERY_N_SEC`, `LOG_FIRST_N` where the agent judges a site needs
rate limiting; no blanket rule; no `--log_dir`).
- Default stderr threshold WARNING (russ: errors and warnings visible by
  default); `--stderrthreshold=0` adds INFO; `--minloglevel`, `--v=N`,
  `--vmodule` documented in README "Flags" and the man page.
- FATAL: dcfs cannot continue safely (invariant violation in the checking
  build; a cache whose schema or identity cannot be reconciled).
- ERROR: the caller got an error dcfs produced rather than forwarded from
  the backing, or dcfs refused to do its job (startup refusals, failed
  reply or close, cache-disk I/O error as EIO, a backing change that
  could not be recorded, a failed recovery probe).
- WARNING: nothing failed for the caller but state is degraded or
  surprising (out-of-band change, unclean shutdown recovered, loose cache
  mode, missing kernel capability with a fallback).
- INFO: the lifecycle narrative (start with source/cache/mount/options,
  recovery summary with counts, each sync point with rows cleared and
  duration, shutdown clean/unclean with reason, first backing access
  after an idle period).
- `--v=1`: one line per request that reached the backing and why;
  `--v=2`: every request with its reply; `--v=3`: SQL statements and step
  counts (today's VLOG(2) SQL moves here).
- Style rules (docs/style.md 1.6/1.7): **return a failed Status or log,
  never both** (the caller or its caller logs, with more context;
  logging too duplicates lines with less context); the Status
  error-message rules from russ's "Style Guidelines for Accumulating
  absl::Status Error Messages" (first error carries what was operated
  on, not why; passing through adds what the callee was asked to do, not
  what the enclosing function does; no terminal punctuation; capitalise
  the first error, not added context; not every level adds context),
  rewritten for this codebase's `StatusBuilder` helpers and `ErrnoToStatus`.
- Delivery: style.md 1.6/1.7 and a design.md "Logging" subsection first;
  then reclassify every existing site (about 63) and every "log and
  return" pair, add the INFO lifecycle lines, document the flags; tests
  assert a line's level where behaviour depends on it.

## 25.4 Test-writing rules (russ, 2026-10-08)

Docs first (style.md's tests section), then the 8.2e tests follow them;
the mechanical conversion of existing tests is 7.5/7.5b.
- **Extend an existing test or write a new one.** A new test when the
  behaviour is new (a new operation, failure mode or invariant) or when the
  setup differs (fixture state, fault injection, mount options, a
  different guest image); its name states the behaviour. Extend an
  existing test when the gap is an unasserted consequence of a scenario
  that test already runs (most mutation survivors are this): add the
  expectation there, in the guest scripts as another `TEST name` check of
  the same scenario rather than another boot. The cost model: a guest
  boot plus setup is the expensive unit, an assertion is free, a harness
  test without a fresh mount is cheap. The debuggability rule that limits
  extending: a failure must say what broke from the test's name plus the
  expectation's message, so an added expectation carries a matcher or a
  message naming the property, and unrelated scenarios never share a test.
- **EXPECT, not ASSERT**, unless continuing would use an invalid value or
  make the later checks meaningless (`ASSERT_OK_AND_ASSIGN` for a value
  the test goes on to use; an `ASSERT` on a precondition every later line
  depends on). One failure must not hide the next.
- **Matchers.** `EXPECT_THAT(value, Matcher)` with gMock and the status
  matchers (`IsOk`, `IsOkAndHolds`, `StatusIs`, `Contains`,
  `ElementsAre`, `UnorderedElementsAre`, `HasSubstr`, `Field`,
  `Property`, `Pointee`) over `EXPECT_TRUE`/`EXPECT_EQ` on computed
  booleans or hand-formatted strings, because the failure message shows
  the whole value and the expectation. Shell guest tests print the
  observed and expected values in the FAIL line for the same reason.
- Owner: a docs commit by an implementer; 7.5/7.5b (matchers, ASSERT to
  EXPECT across existing tests) stay as the conversion step at a quiet
  point.

## 25.5 Style rules: one abstraction over variants; avoid branching (russ, 2026-10-08)

Docs commit to style.md (code section), then applied as code is touched:
- **One abstraction over variants, not an `if` at every use.** When a
  value can come from two sources or a behaviour has two forms (the
  filesystem UUID or the mount-point+fsid fallback; relatime vs noatime;
  a kernel capability present or absent), build one object once from
  whichever applies and give the rest of the code a single interface;
  never branch on the variant at each use site.
- **Branching is discouraged, not forbidden** (russ, 2026-10-08: the rule
  must not come off too strong; sometimes a branch is necessary). Every
  branch is another code path to understand and to test separately, so
  look for the shape that needs none before writing one:
  - inject dependencies and use small fakes instead of test-only
    conditionals: never `if (!in_test) talk_to_db()`; inject the database
    and use an in-memory fake in the test, so production has zero
    test-only branches (AGENTS.md's "fakes, not mocks" and "no code paths
    exist only so a test can run outside the guest");
  - use the numeric or structural properties of values so the absent or
    "off" case needs no test: `int num_foos = 0` rather than
    `optional<int> num_foos` when zero is the right absent value (not
    always: say when it is not), `options.quota = INT_MAX` to turn quotas
    off with no `if` anywhere, an empty set that every loop handles for
    free, a no-op implementation of an interface instead of a null check;
  - one object built once over variants rather than an `if` per use (the
    rule above); tables over if-chains where a table fits.
  `Status` returns with `RETURN_IF_ERROR` are the normal shape of error
  handling and are not what this rule is about.
- `[[nodiscard]]` is permitted (russ, 2026-10-09): expected on functions
  whose return value is the result the caller must handle (a Status, a
  StatusOr, an fd wrapper). Written into style.md by lane-6 with the 15.x
  fix round.

## 25.7 No test-only things in production code (russ, 2026-10-09)

russ: "Style rule: don't add test-only things to prod code. If a test needs
a knob in the prod code, make that knob a real feature of the class /
method. There should be zero `// only use in tests` style comments."
Stronger than AGENTS.md's "test-only code never lives in production
files": a seam a test needs (an injected clock, an observer, a fault
point, a size limit) is designed, named and documented as a feature of
the class, with its production default, and nothing in production code
says it exists for tests. Do, in one step (dcfs-implementer):
- docs/style.md: the rule, with the pattern (constructor injection of an
  interface with a production implementation; options with production
  defaults; observers such as ProtocolEvents, which are the model) and
  the anti-pattern (a method, flag, comment or branch whose only reason is
  a test).
- Inventory: every seam production code exposes that tests use (the
  ProtocolEvents observer and its hooks such as `SqliteTransaction`, the
  `--wrap` fault points, `Checkpoint`, any `*_for_test`, `Hook`, `ForTest`
  name, any comment mentioning tests in dcfs/, bench/, tools/*.c; a first
  grep found one comment, session_loop.h:65 "they nest only in tests", and
  no `Hook`/`ForTest` names in headers); for each, either it is already a
  feature (keep; make the comment say what it is for in production terms)
  or convert it, or move it to testonly/ injection.
- Mechanical enforcement: `tools/repo_shape.py` refuses, in production
  sources, comments that mention tests as the reason for code (`only in
  tests`, `for tests`, `test-only`, `for testing`, `ForTest`, `_for_test`),
  with the known-bad fixture self-check; allowlist entries need a reason.
Owner: dcfs-implementer, next free lane after the P0 queue.
Clarification (russ, 2026-10-09): "Some fakes are meant to be used in
production (such as the no-op trace logger that we use in tests for
formal verification)." A fake that is the production default (the no-op
`ProtocolEvents` the daemon runs with, which the trace tests replace) is
the pattern the rule wants, not a violation; style.md says so.

Status 2026-10-09: 25.7 merged 704f11e (with 25.8 and 7.1d; lane-5). As
built: style.md section 8 (the rule in russ's words, the pattern, the
anti-pattern, the production-default fake as the pattern); repo_shape
`no_test_only_comments` over dcfs/ and bench/ production sources (comments
giving tests as the reason, `ForTest`/`_for_test` names; `tools/*.c` are
the suite's own tools and are not scanned; empty allowlist, a reason per
entry, known-bad self-check failing first); seven comments reworded; one
conversion, `ErrnoNameTable()` removed (the test uses `ErrnoToErrorName`);
inventory verdicts in the commit message (ProtocolEvents and its hooks,
Context::events/clock/interrupts, Checkpoint, FillGuards::max_touched are
features; the `--wrap` fault points are link-time, no seam).

## 25.7b Remove the test peer (russ, 2026-10-09)

The inventory flagged `DirCacheFS`'s `friend testonly::DirCacheFSPeer`,
which the runtime checker's tests use to read the daemon's bookkeeping.
russ: "This is exactly the thing I want to get rid of. A test peer allows
test code to reach into the private internals of a class. Don't do that."
So: remove the friend declaration and the peer. What the checker's tests
read through it becomes observable through a real feature: the
`ProtocolEvents` observer (events carrying the bookkeeping the tests
assert on) or a documented query on `DirCacheFS` with a production use
(statistics, Phase 20, or the idle INFO line), never a getter whose only
caller is a test. Tests first: each test that used the peer is rewritten
against the new feature and shown passing; the peer's header and the
`testonly` target go; repo_shape gains a check that no production class
declares a `friend` from a `testonly` namespace or target (known-bad
fixture). Owner: dcfs-implementer, next free lane; coordinate with 23.11
(which adds a checker rule and may touch the same tests).
Done 2026-10-09, merged a10f58c (lane-5, one commit). As built: a
read-only view `events::Bookkeeping` in protocol_events.h beside the
SharedFd and Lifetime reports; `DirCacheFS` implements it privately and
exposes `bookkeeping()`, which fuse_ops.cc passes to the check hooks on
every request (the production caller; the no-op observer never queries
it); the invariant checker reads only the view (`Lookups`, `Written`,
`HeldFdCount/Limit`, `OpenForWrite*`, `Removed*`, `SharedFileOf`); tests
that break an invariant on purpose edit a copy (`testonly::FakeBookkeeping`,
`InvariantChecker::TamperBookkeeping`), 17 tests rewritten; repo_shape
`no_testonly_friends` (friend declarations naming `testonly::` in
production sources; the "or a testonly target dependency" half is not
checked: add it if a production target ever depends on one); style.md
section 8 updated. Fast 233 + 2; asan on dir_cache_fs_test and
trace_recorder_test green. 23.11's code half will conflict textually in
invariant_checker.{h,cc} and the checker tests on its rebase.

## 25.9 No intentional crashes (russ, 2026-10-09)

russ: "no intentional crashes. E.g. no use of `LOG(FATAL)` or `CHECK`
(`RET_CHECK` is ok because it doesn't crash). I understand the necessity
sometimes, but try hard to avoid it (for instance, another style rule
that's in an Abseil TOTW somewhere: don't call methods that can fail
inside constructors, instead add a static Create method). If you
_really_ feel you need a crash, bring it to me for review and I'll
consider on a case-by-case basis."
- docs/style.md: the rule for production code (dcfs/, bench/, tools/*.c
  shipped binaries): no `LOG(FATAL)`/`LOG(QFATAL)`, `CHECK*`, `QCHECK*`,
  `DCHECK*`, `abort()`, `assert()`, `std::terminate`, or an `exit()` that
  stands in for an error return; a failure is a `Status` (`RET_CHECK` for
  invariants, which returns Internal); fallible construction goes through a
  static `Create` returning `StatusOr` (TotW #42 "Prefer Factory Functions
  to Initializer Methods" and the Google style guide's "Doing Work in
  Constructors"); every remaining crash site is listed in style.md with
  russ's approval and the reason (why the process cannot continue
  correctly), nothing else. Test code and `testonly/` may crash (death
  tests, the checking build's invariant abort are gates).
- Mechanical enforcement: `tools/banned_symbols.txt` bans `abort`,
  `__assert_fail` and Abseil's fatal-log internals in the shipped
  binaries; `tools/repo_shape.py` refuses the macros in production
  sources outside an allowlist whose entries carry russ's approval date
  and the reason (known-bad fixture); clang-tidy's equivalent when 7.5
  lands.
- Audit (a subagent, dcfs-implementer, low effort for the mechanical part):
  the first count on 2026-10-09 found in production code 25 `CHECK`
  family sites (23 `CHECK_*`, 2 `CHECK(`: backing.cc:282 after a
  credential switch fails to restore root, fuse_request.cc:279 on a double
  reply), 1 `abort()` (fork_split.h:40, 26.14f's "parent returned"), 1
  `assert(`, 10 `exit`/`_exit` sites (the wrapper's and daemoniser's
  legitimate exits among them), 0 LOG(FATAL); tests hold 4 LOG(FATAL) and
  44 CHECKs, allowed. For each production site: convert (a Status up the
  stack; a `Create` factory where a constructor does fallible work), or
  write the case for russ in one paragraph each (what state the process
  would be in if it continued). Russ decides the list; the allowlist then
  holds exactly his approvals.
Owner: dcfs-implementer, after the current rounds land (budget), before
25.2.
Status 2026-10-12: Step 25.9 complete (merged cee5005). Converted all first-party
crashes in production code:
- `dcfs/fuse_request.h/.cc`: `ReplyNone` converted to `RET_CHECK(req_.has_value())` returning `absl::Status`.
- `dcfs/fuse_ops.cc`: All 17 pointer null checks converted to `RET_CHECK_NE` inside `Serve` lambdas; redundant `Link` check removed; `Init`/`Destroy` null handling safely logged.
- `dcfs/fork_split.h`: Parent callback returns `int` exit code; `ForkSplit` calls `syscalls::_exit(status)` instead of `std::abort()`.
- `dcfs/startup_channel.cc`: `BecomeDaemon` returns `absl::StatusOr<StartupReporter>`; `DetachDaemon` errors surfaced via `Status`.
- `dcfs/syscalls_backing.h/.cc`: Implemented `PoisonBacking()` and `IsBackingPoisoned()`. Backing syscalls check `IsBackingPoisoned()` and return `absl::InternalError`.
- `dcfs/backing.cc`: `RestoreRoot` sets `syscalls::PoisonBacking()` and calls `fuse_session_exit` on credential restoration failure instead of `CHECK`.
- `tools/style_checks_allow.txt`: All 23 `check_in_production` allowlist entries completely removed and enforced by style checks.

Exception and its inverse (russ, 2026-10-09): "crashes are permitted in
tests when invariants fail that aren't under test. Like if we fail to
write to disk while setting up the database for a test that's checking
whether open() succeeds through dcfs, that's obviously not related to the
test itself, so in test code it's ok to crash (but still prefer to return
errors as appropriate). The inverse applies too. Don't ASSERT/EXPECT
properties that aren't under test. E.g. disk write failures in my example
above should not be an ASSERT (using the googletest ASSERT which
attributes it to a test failure). The way to think about this is that
there's a clear distinction between 'the test failed' and 'the
infrastructure failed to run the test'." So, in the same step: style.md's
tests section says it in those words; setup that is not under test uses
Abseil's plain `CHECK`/`CHECK_OK` (russ: no custom helper, "googletest
understands the difference between 'the process crashed' and
'ASSERT/EXPECT failed'"); the audit converts setup
`ASSERT_OK_AND_ASSIGN`/`ASSERT_THAT(..., IsOk())` in fixtures and test
preambles (the dup of a source fd, a backing mkdir, a database open) to
`CHECK_OK`, and for a `StatusOr` a `CHECK_OK_AND_ASSIGN(lhs, expr)` macro
in the style of `ASSIGN_OR_RETURN` (russ: "use CHECK_OK. I'd also be fine
with adding a CHECK_AND_ASSIGN macro that allows assignment from StatusOr
like how ASSIGN_OR_RETURN works"), defined where `ASSIGN_OR_RETURN` lives
and usable in production code too (it is a crash, so in production only
with russ's approval like any other), leaving ASSERT/EXPECT only on the
property under test (25.4's EXPECT-over-ASSERT rule stands for those);
guest scripts likewise distinguish `fail <check>` (the test failed) from
an infrastructure abort (today `die`/`exit 2` in lib.sh; the harness's
verdict rules already treat a missing RESULT line as a harness failure:
say so in test/qemu/README). Mechanical: repo_shape refuses
`ASSERT_OK_AND_ASSIGN` inside `SetUp()`/fixture constructors of `*_test.cc`
(known-bad fixture); the rest is review.
- Added 2026-10-10: `RestoreRoot` (`backing.cc`) ends in a `CHECK` that the
  thread's credentials are back to root; a production crash for russ's
  ruling (the comment argues carrying on as the wrong user is worse).

## 25.8 Abseil's Tips of the Week as design guidance (russ, 2026-10-09)

russ: "we adopt all of https://abseil.io/tips/. It's a 'rule', but not as
strong of a rule as the Google style guide or other style rules I've
established in the past. Coding and review agents should use it as design
guidance rather than firm rules." So: docs/style.md gets a section near
the top stating the precedence (AGENTS.md and style.md's own rules, then
the Google C++ style guide, then the Tips of the Week as guidance); a
review finding that rests on a tip cites its number (TotW #NNN) and is
advisory unless it also breaks a rule; agents may read a tip online when
a design question matches one (the index page lists titles). The agent
definitions in .claude/agents/ (implementer, protocol, reviewer) name the
tips as guidance in their instructions. No vendoring of the tips. Owner:
dcfs-implementer, together with 25.7.


## 25.11 Xattr writes: one path form for every file type (russ's question, 2026-10-10; queued after the quota reset)

`backing::ApplyXattrOpOn` does a statx for the type and, for a regular
file or directory without an open fd, reopens the object through
`/proc/self/fd/<fd>` for `fsetxattr`/`fremovexattr`, while every other
type takes `setxattr`/`removexattr` on the same `/proc/self/fd/<fd>`
path. The magic link resolves to the same object either way, and the
path form already serves reads of every type (`XattrsOf`, `XattrOf`),
so the reopen branch buys nothing and costs an `open(2)` of the file.
Step: drop the type check and the reopen; apply the path form whenever
no open fd was given (or always: `ProcFdPath` works on the open fd too,
which leaves one lambda per operation and no `ApplyReal`). Keep
`AsCaller` around the syscall; note why the path form works under it
(only fsuid/fsgid/groups switch, the capabilities stay, so the magic
link's ptrace access check passes). Tests: an unprivileged `setfattr`
on a regular file, a directory, a symlink and a FIFO through dcfs, each
read back through the backing, before and after. No behaviour change
intended; the trace model is untouched.

## 25.10 Retry loops out of the daemon (russ's rulings, 2026-10-10; done)

Status, checked 2026-12-28: 25.10a done with 24.11 (90811fa1d, 122318b84),
25.10b 2026-10-24 (93a8d9a9a, ce12c57bf), 25.10c 2026-12-19 (58a3278a3).

Per `docs/style.md` 1.12 and `docs/plan/notes/retry-loops-2026-10-10.md`:
(1) unlink, rename and readdir lose `kAttempts` and the EAGAIN fallback
and retry without bound; the model's retry-or-EAGAIN branch becomes retry
only and gains a liveness property (every begun unlink/rename/readdir
eventually begins its mutation or serves its listing) that TLC checks
under the fairness the code provides; the loop comments name it;
(2) `ListXattrOPath`, `GetXattrOPath` and `GetGroups` size once, read
once, and report ERANGE/EINVAL as the backing would; where a FUSE
request carries the client's buffer size it is passed through once;
(3) `tools/repo_shape.py` refuses `kAttempts`, `attempt`, `attempts`,
`retry` and `retries` as identifiers in `dcfs/*.cc` and `dcfs/*.h`
(comments excepted), with no allowlist unless russ approves a loop.
The governing principle (russ, 2026-10-10, style 1.12): each FUSE
operation keeps the contract the backing's syscall gives its caller;
ERANGE-on-races where the backing says ERANGE, atomicity where the syscall
is atomic, however many internal retries that takes. The step audits every
FUSE handler against that question, not only the six loops found, and
lists any handler whose answer can depend on dcfs's own bookkeeping racing
itself. Protocol agent (the model changes), tests first for (2): a reader
racing a writer sees ERANGE once. No behaviour change for (1) today, since one
request runs at a time.

**Signals (russ, 2026-10-17, added to 25.10):** first confirm in the code
what happens today to an EINTR a backing syscall returns (reported to the
client? which handlers?). Then: dcfs's own signals never
interrupt a backing syscall. The daemon blocks SIGHUP, SIGINT and SIGTERM
from the start of `main` (before any thread) and reads them through a
`signalfd` in `SessionLoop`, so shutdown happens between requests and a
backing syscall cannot return EINTR because of them; libfuse's
`fuse_set_signal_handlers` goes. Test first: a SIGTERM during a slow
backing syscall (an interruptible wait in the guest) reaches the client
as the syscall's real answer, not EINTR, and the daemon then exits
cleanly. Check whether `SA_RESTART` handlers would still cover a
reachable window (a signal before the mask is set, a forked child, another
thread); add them only for a window that exists, named in a comment (style
1.10a). 25.28c's timerfd shares the loop. The model already starts a clean
shutdown only with no request in flight (`BeginShutdown` in dcfs.tla); the
signalfd makes that true of the code (russ, 2026-10-17, asking whether
the model covers signal delivery): trace validation refuses a trace in
which shutdown begins while a request is in flight, and a test sends
SIGTERM during a slow request and sees the request answered, then a clean
shutdown. Style 1.12 gains: "dcfs's own
signals never interrupt a backing syscall; they are read in the session
loop."

**Split into reviewed slices (backlog order, russ, 2026-10-19: "Yes I approve
proposal 2 as a whole."; `process.md` `rule-reviewed-slices`).**
- **25.10a — merged into 24.11.** Same unlink, rename and readdir retry
  loops; 24.11 carries the model-first races, liveness property,
  `atomicity_eagain.cfg` retirement and enforcement. This is a scope
  consolidation, not a claim that the retry fix has merged.
- **25.10b** xattr size queried once (ERANGE), tests first. No prerequisite;
  may run in parallel with 25.10a. Done 2026-10-24 (93a8d9a9, ce12c57b): a
  miss keeps the full refresh and answers from the cache at the client's
  size; only a refresh that gets ERANGE leaves the xattrs unknown and passes
  the client's request through once (the orchestrator's ruling, from "behave
  like the backing, only faster"); GetGroups reports EINVAL once.
- **25.10c** signalfd, before 25.28c's code (they share `SessionLoop`). It
  turns 12.21's "shutdown only idle" row from unenforced to enforced.
  Prerequisite: 24.11 (25.10a merged into it).

## 25.12 `absl::FixedArray` for buffers of known size (russ, 2026-10-10; dispatched)

Style 1.2: a buffer sized once from a syscall's answer, a header field
or a count, filled once and read, is an `absl::FixedArray`, not a
`std::vector<T> v(n)` or a `std::string(n, '\0')`. Sweep `dcfs/*.cc`,
`dcfs/*.h` and `tools/*.cc` (production files; tests where the same
pattern is a one-line change); the example that set the rule is
`GetGroups` in `backing.cc:2094`. Where a caller expects a vector
(`GetGroups` returns `StatusOr<std::vector<gid_t>>`) the return type
changes too if every caller only reads it, else the FixedArray is the
buffer and the vector is built from it once. The retry loop in
`GetGroups` is left as is (25.10 removes it). Mechanically: a
`tools/repo_shape.py` check refusing `std::vector<T> name(expr);` and
`std::string name(expr, '\0')` in `dcfs/` production files outside
`tools/repo_shape_fixed_arrays.txt` (an allowlist with reasons that only
shrinks, empty if the sweep is complete), with its unit test. Owner:
dcfs-mechanical.

## 25.13 No code for the impossible: survivors block, confessions refused (russ, 2026-10-10, "I agree")

Closed 2026-12-28 (russ: "build the "cannot happen", drop the mutation testing
requirement"). Item 1 is dropped, not built. Item 2 is built, and is in
groundrules for every project (russ, 2026-12-28: "I actually want it to be part
of groundrules"). `shared_source_checks` of `tools/repo_shape` runs it, and each
check that groundrules gets after it, over the C and C++ of `dcfs/` and
`tools/`, but for the tests. One old comment had such a phrase and was reworded,
so there is no list of old ones. The step was:

Style 1.10a. Two mechanical checks and one backlog:
1. **Surviving mutants fail the per-push job.** `mutation-changed`
   (.github/workflows/ci.yml, tools/mutation/mutate.py `changed`) exits
   non-zero when a C++ mutant of the touched functions survives the small
   tier and trace validation (today: a summary line). Resolution is a
   test, a deletion, or an `equivalent.txt` entry with a reason; the
   job's summary says so next to each survivor. The TLA+ half (12.13)
   stays advisory for now (its survivors are design findings). First run:
   triage the backlog the last weekly `mutation-survivors` artifact lists
   for the files the next pushes touch; a push that touches a function
   with an old survivor pays for it then, which is the intended pressure.
   Owner: dcfs-investigator for the job, the orchestrator files survivors.
2. **Confession phrases refused.** `tools/repo_shape.py` refuses, in
   comments of `dcfs/*.cc`, `dcfs/*.h` and `tools/*.cc` production files,
   the phrases of style 1.10a ("cannot happen", "can't happen", "shouldn't
   happen", "just in case", "be exact anyway", "defensive", "paranoia",
   "for safety"; case-insensitive, word-bounded), outside
   `tools/repo_shape_confessions.txt` (`path count | reason`, only
   shrinks). Unit-test fixtures as the sleep check has. The first run's
   hits are the backlog: each is deleted, turned into a RET_CHECK that
   names the invariant, or listed with a reason. Owner: dcfs-mechanical,
   after 25.12 (same file, same lane).
3. The agent definitions carry the reachability question (done 2026-10-10).

## 25.14 No `dcfs::` inside dcfs; no `Dcfs` prefix (russ, 2026-10-10; after 25.12, lane-2)

Style 1.3's two new paragraphs. Mechanical agent, two commits, check
first each time: (1) `tools/repo_shape.py` refuses `dcfs::` outside
`#define` lines in `dcfs/*.cc` and `dcfs/*.h` (tests included: they are
in `namespace dcfs` too), with fixtures; then the 38 call sites lose the
qualifier (`dcfs::DcfsErrnoToStatus` 27, `dcfs::ErrnoToStatus` 10,
`dcfs::StatusToErrno` 1; `syscalls_backing.h:141` among them). (2)
`repo_shape.py` refuses identifiers matching `^Dcfs[A-Z]` in `dcfs/*.h`
and `dcfs/*.cc`; `DcfsErrnoToStatus` becomes `ProducedErrnoToStatus`
(russ to confirm the name; the agent uses it unless told otherwise) with
`status.h`'s comments and `docs/style.md` 1.6's mentions updated;
`DcfsMountDevice` (`mount_dcfs.h:86`) is renamed to say what it is (the
source device of a `fuse.dcfs` mount in mountinfo: e.g.
`MountDeviceOfFuseDcfs`, with the contrast named in its comment) or
allowlisted with that reason if no name reads better. No behaviour
change; clang-format; `bazel test --config=fast //...` and
`//tools/...` green.

25.12 merged 2026-10-10 (7c23d43, mechanical agent, two commits): the
repo_shape `fixed_arrays` rule with fixtures; eleven sites converted
(backing.cc six, file_handle.cc two, fuse_request.cc two, main.cc one);
`GetGroups` keeps its vector return (callers and tests hold one) and
builds it once from the FixedArray; one allowlist entry remains
(fuse_request.cc's groups buffer, resized to a second call's count).
Finding for 7.6: the pinned clang-format (22.1.8) reflows hundreds of
lines of the untouched tree, so no format check exists today and the
baseline is not clean; 7.6's one-time reformat is where that lands.

## 25.15 Function shape: guards, straight line, cancellable undo (russ, 2026-10-10; after 25.14, lane-2)

Style 1.6a. Rewrite `SwitchTo` exactly as the worked example (the
read-back checks go: the cause they guarded is unreachable from a FUSE
request, say so in the commit), then the other `absl::Status status;`
accumulators in `dcfs/*.cc` (ten `if (status.ok())` ladders today) where
the preferred shape fits; where something must happen between the
failure and the return that a `Cleanup` cannot express, leave the ladder
and add the one-line reason. Hand-written undo in error branches becomes
a `Cleanup` with `Cancel()` at the commit point. No behaviour change;
the existing tests cover these paths (check `backing_test.cc`'s SwitchTo
cases still pass and still fail on the old bug they were written for).
Also: `RestoreRoot`'s `CHECK` is a production crash; it goes on 25.9's
list for russ, not changed here. Owner: dcfs-implementer (judgement per
site), medium effort. The clang-tidy checks named in 1.6a land with 7.5.

## 25.16 Nullability on every pointer; references where never null (russ, 2026-10-10; after 25.15, lane-2)

Style 1.2's nullability bullet. Implementer, in this order, each a
commit: (1) the warnings: `-Wnullability-completeness` and
`-Wnullable-to-nonnull-conversion` as errors for our targets (how 7.3
scopes warnings to our code; if 7.3 has not landed, the two flags on our
`copts` now), which pass trivially while no file annotates anything;
(2) `dcfs/*.h` first, one header at a time: each parameter or member
that is never null becomes a reference where a reference can go, else
`absl_nonnull`; an optional, non-owning, read-only argument becomes
`absl::optional_ref<const T>` (russ, 2026-10-10); each other that may be
null becomes `absl_nullable`, and its
dereferences are checked to sit behind a null test; `unique_ptr` and
`shared_ptr` members and returns get the qualifier too; the first
annotation in a file turns the completeness warning on for that file,
so each header's `.cc` and tests follow in the same commit; (3) the
`.cc` files' internal pointers; (4) the repo-shape check for a raw `*`
or a `unique_ptr`/`shared_ptr` without a following `absl_nonnull` /
`absl_nullable` in `dcfs/*.h` (declarations only; `*` in expressions is
not a pointer declarator: the check may be approximate and allowlist
what it cannot parse, with reasons). The libfuse callbacks and
`fuse_req_t`-style C types keep their C signatures at the boundary and
get the qualifier on our side of it. No behaviour change; a nullable
pointer found dereferenced without a check is reported, not silently
fixed (it is a bug with a test first). About 30 raw pointers in headers
today, 2 smart pointers.

25.14 merged 2026-10-10 (cf12b7d, mechanical agent, two commits): the
`namespace_qualifiers` rule is scoped by namespace depth (global-scope
uses in main.cc and four test files keep their qualifier, rightly); 40
in-namespace sites dequalified; no ambiguity found; `project_prefix`
rule; the two renames with docs/design.md updated. No allowlist for
either rule.
Amended 2026-10-10 after 25.21: the gate is the `pointer_without_nullability`
clang-query matcher (report-only today, 430 sites: 197 production, 233
test), switched to enforced at the end of this step; no repo_shape check.
A pointer behind a typedef is not seen by the matcher: the sweep greps for
those by hand.

## 25.17 The short status macros everywhere (russ, 2026-10-10; after 25.15, lane-2)

russ: "create macros called `RETURN_IF_ERROR` and `ASSIGN_OR_RETURN` that
are aliases of `ABSL_RETURN_IF_ERROR` and `ABSL_ASSIGN_OR_RETURN`
respectively, then use the shorter versions throughout the codebase."
Abseil ships the aliases behind `ABSL_DEFINE_UNQUALIFIED_STATUS_MACROS`;
25.15's first commit turns that on from `//dcfs:status` and makes
`dcfs/status.h` refuse to build without it. This step: mechanical agent
replaces every `ABSL_RETURN_IF_ERROR(` and `ABSL_ASSIGN_OR_RETURN(` in
`dcfs/`, `tools/` and `bench/` (837 uses in 28 files at count time) with
the short name, reformats the touched lines (shorter names re-wrap),
checks every target that uses them depends on the define (build), and
adds a repo-shape check refusing the `ABSL_` spelling of the two in our
C++ (fixture tests; no allowlist). docs/style.md's remaining mentions
follow. No behaviour change.
Also in this step (russ, 2026-10-10, style 1.2's algorithms bullet):
every `std::<algorithm>(first, last, ...)` whose range is a whole
container becomes the `absl::c_` form from `absl/algorithm/container.h`
(`std::copy` 3, `std::sort` 3, `std::end` 4 today, in dcfs/, tools/ and
bench/, tests included; dep `@absl//absl/algorithm:container`), and a
repo_shape rule refuses the `std::` spelling of the algorithms Abseil
wraps (the list from the header's `c_*` names) outside
`tools/repo_shape_std_algorithms.txt` (`path count | reason`, only
shrinks: a deliberate sub-range is the one reason), with fixtures.
And (russ, 2026-10-10, style 1.2's nodiscard bullet): the 38
`[[nodiscard]]` before `absl::Status`/`StatusOr` return types go (the
type is must-use already); a repo_shape rule refuses the attribute, or
`ABSL_MUST_USE_RESULT`, directly before those two types, no allowlist;
`[[nodiscard]]` on `FileDescriptor` and report-struct returns stays.
And (russ, 2026-10-10, style 1.2's banned bullet): `std::function`,
`std::unordered_map`, `std::unordered_set`, `std::chrono` are refused
outright by repo_shape in all our C++ (no allowlist), and the existing
uses go: `session_loop.h`'s two `std::function` (AnyInvocable or
FunctionRef by ownership: say which and why), the one test's
`std::chrono` (absl::Time/Duration).
Amended 2026-10-10 after 25.21: the repo_shape rules this step planned
for `std::function`/`std::chrono`/`std::unordered_*` (`banned_std`, 49
sites: 2 production, 47 test) and for iterator-pair algorithms
(`iterator_pair_algorithm`, 18 sites) exist as clang-query matchers with
allowlists; this step empties those allowlists instead of adding rules.
The `ABSL_` macro spelling and the `[[nodiscard]]`-before-Status rules
stay repo_shape (text patterns).

## 25.19 Abseil utilities catalogue (russ, 2026-10-10; dispatched, lane-4)

russ: "send a researcher to look across the Abseil codebase to see what
kind of utilities there are, and make a summary for coders and reviewers
to refer to." Investigator reads the pinned Abseil (20260817.0) from the
output base and writes `docs/abseil-utilities.md`: a swaps table
(hand-written or `std::` pattern → Abseil utility, each marked with the
style rule that already demands it), a section per `absl/<dir>` with the
headers that matter and their entry points, what dcfs already uses, the
sites that hand-roll a utility instead (counts, as candidates for a
sweep step), and a ten-question reviewer checklist. Reference, not
essay; states the pin and how to refresh. docs/style.md then points to
it from 1.2, and the agent definitions tell coders and reviewers to use
it. Follow-up: the sweep of candidates (25.20, by count and risk).

25.19 merged 2026-10-10 (7c92256): `docs/abseil-utilities.md`, 463 lines,
read from the pinned headers; about 100 swap rows, per-directory entries
with dcfs's include counts, a ten-question reviewer checklist, 24 sweep
candidates with counts. Pin facts: `status_builder.h`, `Overload`,
`optional_ref`, `linked_hash_map`, `bind_back`, `simulated_clock` exist;
no `Nonnull<T>` aliases (macros only); no `ASSERT_OK_AND_ASSIGN` (ours).
Style 1.2 and the agent definitions now point at it. Items for russ:
`escape.cc` is near `absl::CHexEscape` but Abseil also escapes `'` (keep
unless ruled); `optional_ref<const T>` as a third option beside a
reference and `absl_nullable` (no ruling); the 24 `fprintf`/`std::cout`
sites that are the helpers' own output (usage, `--version`, the fsck
report) are not log lines (ask before changing).

## 25.20 Sweep of the catalogue's candidates (after 25.17; mechanical, lane-2)

From `docs/abseil-utilities.md` section 4, by count and risk, no
behaviour change, each family its own commit, tests first where a
rewrite could change output (StrFormat for printf): string `+` chains
with a literal (21 prod lines, 4 files; `umount_helper.cc:101` the one in
the daemon), `std::to_string` (3), `snprintf`/`printf` (8),
`strtoull`/`atoi` in bench (8), `find() != npos` (4), the `substr`
prefix test (`mounts_below.cc:103`), the three hand-written splits
(`SplitXattrList`, `mount_dcfs.cc`, `bench/tree.cc`) where
`absl::StrSplit` with the right delimiter fits (NUL-separated lists: check
`ByChar('\0')` on a string_view with embedded NULs keeps the bytes rule),
`std::function` in `session_loop.h` (2: `absl::AnyInvocable` or
`FunctionRef` by ownership), `std::map` in bench (1), the two stale alias
includes (`file_handle.cc:20`, `main.cc:41`), `BytesToHexString` in
`file_handle.cc` versus `absl::BytesToHexString`. Tests get the same
treatment in a second pass. Also (russ, 2026-10-10: "Switch"):
`dcfs/escape.cc` is replaced by `absl::CHexEscape` (Abseil also escapes
the single quote; accepted); test first: the escape tests' expectations
change where a `'` appears, every golden that holds an escaped name
(strace goldens, trace fixtures, log-line tests) is re-baselined in the
same commit with before/after quoted, and the bytes rule (names are
bytes, escaped whenever printed, style "File names are bytes") is
re-checked on the call sites. `device_id.cc`'s hex and the `CHECK` family (25.9) stay excluded. The 19
program-output sites (six in dcfs/: three `--version`, usage, fsck's
report; thirteen in bench/) become `absl::FPrintF`/`PrintF`/`SNPrintF`
with byte-identical output as the test (style 1.6a's program-output
ruling, 2026-10-10).
Also (russ, 2026-10-11, style 1.2's callables bullet): `Scope` in
protocol_events.h takes two pointers to member functions; `begin` becomes
an `absl::FunctionRef<void(Context &)>` parameter (the caller binds its
arguments with `absl::bind_front` or a lambda), `end` an
`absl::AnyInvocable<void(Context &, const absl::Status &)>` member bound
to the events object; every other function-pointer or member-pointer
callable in dcfs/ follows the same split (grep `(*` and `::*` in
parameter and member positions); a `function_pointer_callable` matcher
with the one gtest-table site allowlisted with its reason.
Also (russ, 2026-10-11, TotW #103, style 1.2's flags bullet):
`IsDcfsFlagFile` in dcfs/main.cc matches every file under a `dcfs/`
directory for Abseil's `--help`; all three flags already live in
dcfs/main.cc, so the predicate becomes "ends with `dcfs/main.cc`", its
stale comment ("our flags live in dcfs/*.cc") goes, and a repo_shape
rule refuses `ABSL_FLAG(` / `absl::GetFlag(` outside main files (no
allowlist; fixtures). A test that `--help` lists the three flags under
the installed name, if none exists.
Also (russ, 2026-10-11, style 1.2's locals bullet): the `const_local_value`
matcher under tools/style_matchers/ (a const-qualified local VarDecl of
non-reference, non-pointer type, not constexpr, not static; fixtures
both ways) with today's sites allowlisted; then the sweep drops `const`
from locals where nothing relies on it (a value a later line relies on
keeps it with a word why), about 88 production sites.

## 25.21 Zero-token style checks: clang-query matchers and clang-tidy readability now (russ, 2026-10-10, "Do it"; dispatched, lane-4)

The pinned LLVM ships `clang-query`, `clang-tidy` and `run-clang-tidy`.
A host-side Bazel test runs, over our C++ with the real compile flags
(a compilation database from the Bazel action graph, or the aspect 7.5
plans; whichever is smaller to land now), (1) clang-tidy with
`readability-else-after-return`, `readability-misleading-indentation`,
`readability-function-cognitive-complexity` (Threshold 15; a finding
reads "break up this function"); widened the same day (russ: "there's a
lot more clang-tidy checks that enforce style guide rules we already have
... Let's turn on all the existing checks that make sense in our codebase
or that enforce rules we have") to 7.5's full set plus `google-*` (the
Google style guide is ours) and `abseil-*` (the Abseil rules of 1.2 and
the catalogue), `WarningsAsErrors: '*'`, a deny-list with a reason per
entry (trailing return types, identifier length, cppcoreguidelines not
enabled, ...), the first run's findings in the shrinking allowlist and
their counts per check as the sweep backlog; this lands 7.5's check set,
leaving 7.5 the aspect if the compilation-database route is taken; and
(2) one AST-matcher file per style rule that is structural: a `Status`/`StatusOr` local declared without an
initializer (1.6a, report-only: preference); an `if` ending in `return`
followed by `else`; a happy path nested in `if (x.ok())`; a `std::`
algorithm whose range arguments are `x.begin()`/`x.end()` of one object
(1.2); a lambda capturing by reference and assigning to the capture
(ruling 1); a pointer-typed parameter, member or return with no
`absl_nonnull`/`absl_nullable` (1.2; report-only until 25.16 lands);
`CHECK`-family calls in production targets (1.6b); `std::function`,
`std::chrono`, `std::unordered_map/set` (1.2); `dcfs::` qualification
inside `namespace dcfs` (1.3; replaces the regex when the matcher is
exact). Each matcher has a known-bad fixture and a shrinking allowlist
(the existing `tools/repo_shape_*.txt` shape); the first run's counts
per rule are the backlog for 25.22's census to skip. Zero marginal
tokens afterwards. Owner: dcfs-investigator (the hermetic wiring is the
work); the matcher files are small and reviewed by the orchestrator.

## 25.22 Style census by a low-cost model, function by function (russ, 2026-10-10; after 25.21)

A Haiku mechanical agent walks every function in `dcfs/*.cc`, `dcfs/*.h`,
`tools/*.cc`, `bench/` (tests in a second pass) with a fixed card of
yes/no items written as detectable patterns with a quoted line each
(confession phrases; a comment that restates the statement under it;
the same three-statement handler repeated in one function; a hand-rolled
utility from `docs/abseil-utilities.md`'s swaps table; a name beginning
with the namespace or project word; program output through iostreams or
the printf family), skipping what 25.21's matchers already report. A
function over 60 lines or over the complexity threshold gets the single
finding "break it up" and no further items. Output: one JSON findings
file per rule with counts and sites, committed under
`docs/plan/notes/style-census-<date>/`, which becomes the ordered
backlog: each rule a check-first-then-sweep step by count. Judgement
rules (reachable cause, one mechanism, what a name distinguishes) are
not on the card. Budget note: Haiku's two sweeps this week (25.12,
25.14) moved the weekly meter imperceptibly; this replaces reviewer
tokens rather than adding to them.

25.15 merged 2026-10-10 (implementer, five commits; first
dcfs-style-reviewer pass: seven findings fixed, six questions ruled by
the orchestrator and russ into style 1.6a): the short status macros
enabled from //dcfs:status with a guard; SwitchTo as the worked example;
`syscalls::setfsuid`/`setfsgid` return a Status (sentinel refused with
EINVAL, read-back, EPERM if it did not take; `fsuid()`/`fsgid()` query
irregulars; the read-back test restored against the wrapper, failing
first); ProbeRecoveredRow helper, FallocateFd's explicit End gone,
RollBack helper, no joined statuses. Ladders kept with reasons:
FallocateFd's carried status (End before the failure's refresh),
Transaction's pair (the pragma restore runs whatever the body returned).
The wrappers' EPERM branch has no test (as root the kernel accepts every
id but the sentinel). Not done here: the other `if (x.ok()) {` nested
happy paths (12 remain; `sqlite.cc`'s RunTransaction next to touched
code), for 25.21's matcher backlog.

25.21 reported 2026-10-10 (lane-4, one commit; merge pending a rerun on
the rebased tip): an aspect (`tools/style_checks.bzl`) runs the pinned
clang-tidy and clang-query as sandboxed, cached actions per cc target
with the real flags; `//tools:style_checks_test` compares the outputs
with `tools/style_checks_allow.txt` (keys file|function|check|count,
719 keys, 1354 findings), `style_matchers_test` checks each matcher's
known-bad/good fixtures, a self-check test. `.clang-tidy`: 7.5's groups
plus google-* and abseil-*, minus clang-analyzer-* (120 of 140 s on
fsck_test.cc, over 20 min on dir_cache_fs_test.cc: a separate large
target later) and a 21-entry deny-list with reasons
(abseil-unchecked-statusor-access segfaults clang-tidy 22.1.8). Top
counts: misc-include-cleaner 560, designated-initializers 60,
cert-err33-c 49, unused-parameters 44, cognitive-complexity 41 (22
production), google-runtime-int 31, implicit-bool-conversion 26,
concurrency-mt-unsafe 26. else-after-return and misleading-indentation:
zero. Matchers enforced: capturing_mutating_lambda 89, banned_std 49,
check_in_production 26, iterator_pair_algorithm 18, happy_path_nested 1,
dcfs_qualified_inside_dcfs 0 (replaces the repo_shape regex, deleted);
report-only: pointer_without_nullability 430, status_uninitialized 18.
Cost: 198 actions, 9 min cold at 4 jobs when a core header changes, 26 s
no-op; placement (fast vs presubmit) is an open question for russ with
the agent's recommendation to follow. 7.5's remainder: the aspect
failing the build itself rather than through the test.

25.22 merged 2026-10-10 (e1d0b95, docs only): the census under
`docs/plan/notes/style-census-2026-10-10/`. Honest status: the Haiku
agent used pattern detectors over a line-scan enumeration (713
definitions in 49 production files), not a reading pass, so the
judgement-shaped card items (comment restates code, repeated handler)
came back empty and the counts are line matches. Useful anyway:
break-up 32 functions over 60 body lines; hand-rolled-utility 63 items
in 30 functions (nine of the top ten in bench/); nested-happy-path 6;
status-carried 8 (advisory); name-repeats-scope 2; confession 1. Test
pass not started. Conclusion for the orchestrator: the tier-1 reading
pass is not something Haiku does on its own; the backlog is ordered from
25.21's tidy counts plus this list, and the sweeps are the next steps.

## 25.23 clang-tidy auto-fix sweeps, by check (after 25.17; mechanical, lane-2)

A `bazel run //tools:style_fix -- --check=<name>` target (the aspect's
flags, clang-tidy `--fix` applied in the workspace, like
`//tools:format` will be) and one commit per check, largest first,
where clang-tidy's fix is mechanical and the tests prove equivalence:
misc-include-cleaner (560), modernize-use-designated-initializers (60),
misc-unused-parameters (44, where the parameter is truly unused: keep
names in overrides), readability-inconsistent-ifelse-braces (36),
modernize-raw-string-literal (32), google-readability-braces (24),
misc-use-internal-linkage (19), performance-noexcept-move-constructor
(12), modernize-use-emplace (11), performance-avoid-endl (8, superseded
by 25.20's PrintF change where it overlaps), modernize-loop-convert (7),
and the under-five checks with fixes. Each commit shrinks
`tools/style_checks_allow.txt` by exactly its findings; `--config=fast
//...` green between commits. Not auto-fixed (judgement, separate
steps): cognitive-complexity 41 plus the census's 32 break-ups (Sonnet,
function by function, 25.24), google-runtime-int 31 (types are a design
choice: 25.25 with a reading), bugprone-unchecked-optional-access 30,
concurrency-mt-unsafe 26 (getenv/strerror: syscalls.h or absl
equivalents), cert-err33-c 49 (unchecked returns of C calls: each is a
Status or a deliberate ignore).

25.17 merged 2026-10-10 (4b804dc, mechanical agent, eight commits):
repo_shape rules `absl_prefixed_status_macros` (835 uses swept to the
short names) and `nodiscard_on_status` (38 sites); `banned_std` and
`iterator_pair_algorithm` matcher allowlists emptied (session_loop's
callback an AnyInvocable, FunctionRef where only called, a plain function
pointer for the const gtest parameter table, the test stopwatch on
`syscalls::clock_gettime(CLOCK_MONOTONIC)`; `absl::c_copy/c_sort/
c_reverse/c_count_if/c_binary_search/c_contains`); deps declared. Rulings
made here: a captureless callback stored in a const table is a plain
function pointer; the CLOCK_* include-cleaner finding is a tool conflict
(include-cleaner credits only <time.h>, deprecated-headers forbids it in
C++), one allowlist line with the reason, to be settled once in 25.23.

25.23 part 1 merged 2026-10-10 (4608f4f, mechanical agent, three
commits): `bazel run //tools:style_fix -- --check=<name> <files>` runs
one clang-tidy check with `--fix` under the aspect's own flags (a
`.flags.txt` output per source from the aspect, one flag source) and
clang-formats the changed lines; misc-include-cleaner 570 → 393 findings
(46 files fixed, 21 reverted whole because the tool removed a header it
does not credit for a macro (sys/mount.h MS_*, sys/xattr.h XATTR_*,
sys/ioctl.h), picked glibc-internal or kernel headers (bits/*,
asm-generic/*), or added a deprecated C header; those 21 are the hand
work); modernize-use-designated-initializers 60 → 0. Gaps: the fixer
has unit tests of its arithmetic but no end-to-end fixture test (a
py_test sandbox cannot reach the execution root and sysroot; a
`sh_test` with the real toolchain, or a `bazel run`-driven check, is the
follow-up); the CLOCK_* include-cleaner case is unsettled (the tool
credits no header at all for CLOCK_MONOTONIC/REALTIME: a
`syscalls.h` named constant or a deny of that symbol family in the
check's options is tomorrow's decision).

## 25.24 No `char *` for strings: convert at the boundaries (russ, 2026-10-11; after 25.20, implementer, lane-2)

Style 1.2's bullet. (1) The `char_pointer_string` matcher under 25.21's
aspect (a `char *`/`const char *` parameter, return type, field or local
VarDecl; fixtures both ways), with the boundary files' sites allowlisted
(`dcfs/syscalls.h/.cc`, `syscalls_backing.*`, `syscalls_process.*`,
`sqlite.cc`, `fuse_ops.cc`, `fuse_request.cc`) and every other file at
zero after (2). (2) The sweep, by file: `main.cc` (argv →
`std::span<const std::string_view>` or the existing vector of strings,
immediately; the `IsDcfsFlagFile`-style predicates take `string_view`),
`fsck.cc`, `backing_capture.cc`, `umount_helper.cc`, `fuse_request.h`,
`sqlite.h` (its public surface takes `string_view`; the C API calls in
`sqlite.cc` copy to a `std::string` when the API needs NUL termination,
or pass `data()`/`size()` where it takes a length, which SQLite's bind
and prepare do), `bench/`. Wrapper signatures in `syscalls.h` take
`std::string_view` (`openlog(std::string_view ident, ...)`,
`execv(std::string_view path, std::span<const std::string_view> argv)`,
...) and do the `std::string(view).c_str()` copy inside; where a
syscall keeps the pointer past the call (`openlog` keeps `ident`;
`execv`'s argv must be NUL-terminated `char *` arrays) the wrapper owns
the storage or documents the lifetime. (3) The libfuse boundary:
`fuse_ops.cc` converts each callback's `const char *name` on its first
line and passes `string_view` down; `fuse_reply_*` conversions stay in
`fuse_request.cc`. No behaviour change; the bytes rule (names are
bytes; embedded NULs cannot occur in names but can in xattr values,
which are not strings) re-checked at each conversion. Tests follow in a
second pass.

## 25.25 Function-shape sweep of the rest (russ, 2026-10-11; after 25.24, implementer, lane-2)

russ, on `RaiseFileLimit` in dcfs/main.cc: "a good example of a function
that's not following the 'do stuff; handle errors; do other stuff'
paradigm." Its shape today: the nr_open read's happy path sits inside an
`if (value.ok()) { ... } else { log }`; a `const struct rlimit limit`
copy of `*current` (1.2's non-const default, and the copy is not
needed); the two setrlimit attempts and their diagnostics are tangled
across four branches. The shape 1.6a asks for: getrlimit, handle, return;
`want` from a helper `NrOpenOrHardLimit(const rlimit &)` that reads
/proc/sys/fs/nr_open, logs once if unreadable and returns the larger of
nr_open and the hard limit; `setrlimit` to `want`; if not ok, log the nr_open
refusal right there and fall through; `setrlimit` to the hard limit; if
not ok, log that and return; blank lines between the four things (russ,
2026-10-11: the message lives where the failure is found; blank lines
separate the things, error handling is part of its thing). Sweep: this function first, then every function the
`happy_path_nested` matcher and the census list (`nested-happy-path` 6,
`status-carried` 8, the 12 `if (x.ok()) {` sites 25.15's reviewer counted,
`sqlite.cc`'s RunTransaction among them), then the 32 `break-up`
functions and the 22 production cognitive-complexity findings function
by function, each a commit with the shape it got and why, tests green,
no behaviour change; a function whose split needs a new seam gets a
one-line reason and stays. The dcfs-style-reviewer passes over the
result (questions ruled by the orchestrator).

25.23 part 2 merged 2026-10-11 (b49c64f, 18 commits, mechanical agent):
include-cleaner by hand on 27 files (IWYU keep pragmas on the macro
headers, bits/* and asm-generic/* replaced by the public headers,
deprecated C headers to their C++ forms): 390 → 88 findings; then the
auto-fixable checks one commit each: raw-string-literal 32 → 0,
braces-around-statements 24 → 0, noexcept-move-constructor 12 → 0,
use-emplace 11 → 1, loop-convert 7 → 0, and twelve smaller checks
(override, starts-ends-with, for-range-copy, redundant-string-cstr,
inefficient-vector-operation, unnecessary-value-param,
return-braced-init-list, string-find-str-contains, move-const-arg,
concat-nested-namespaces, avoid-endl, unnecessary-copy-initialization).
Left as found, with reasons: inconsistent-ifelse-braces (all 36 inside
gtest macro expansions, where fix-its do not apply); use-internal-linkage
(its fix is `static`, which trips use-anonymous-namespace; the right fix
is an anonymous namespace: judgement, 25.25's list); CLOCK_* (clang 22's
include-cleaner maps no header to the POSIX clock ids; two allowlist
lines with the reason, a tool gap); six checks whose fix changed nothing
or created another finding. Remaining for the judgement steps:
unused-parameters 44, cert-err33-c 49, google-runtime-int 31,
unchecked-optional-access 30, concurrency-mt-unsafe 26,
cognitive-complexity 41 (25.25), use-internal-linkage 19.

25.9 rulings (russ, 2026-10-11) and the step as it now stands, for the
temporary orchestrator: (1) RestoreRoot: no crash; on a failed restore it
sets a process-wide poisoned flag and calls fuse_session_exit, and the
syscalls_backing door refuses every later backing syscall with a Status
(style 1.6b's poisoned-subsystem pattern); test with the setgroups fault
fake: the daemon ends orderly, no backing syscall follows. (2) ForkSplit:
`parent` returns the exit status and ForkSplit `_exit`s with it; the abort
goes. (3) fuse_ops: the impossible null checks deleted; cannot-refuse-INIT
logs ERROR and exits the session. (4) The audit's other conversions as
written (ReplyNone to RET_CHECK; the exit sites that are ordinary child
exits stay, they are not error returns in disguise; BecomeDaemon returns
StatusOr). (5) Mechanical enforcement: the clang-query matcher
`check_in_production` already exists (23 sites allowlisted, enforced); its
allowlist empties with this step; `tools/banned_symbols.txt` gains `abort`,
`__assert_fail` and Abseil's fatal-log internals for the shipped binaries
(it has none of them today). Protocol agent; test first. Design question
left open by russ: the backing door as an injected class.

## 15.13 The cache database is root-owned 0600, always (russ, 2026-10-11)

russ: "today the cache database is not _guaranteed_ to be owned by root
... Just make it owned by root and drop the complicated logic." main.cc's
rule that the cache file's permission set may grant no more access than
the backing's (the comparison and its error naming both sets, lines
~119-182) goes: the daemon creates the database 0600 as root, refuses an
existing file that is not owned by root or not 0600 (no fix-up, no
WARNING path: the administrator fixes it), and the README's section on
cache permissions says that one rule. Tests: the permission-comparison
tests become the two refusals. No back-compat. Mechanical.

## 25.27 Mechanical duplicate-code detection (russ, 2026-10-11; done in part; russ 2026-10-18: "Yes. Enqueue 25.27")

Status, checked 2026-12-28: the report of duplicate functions is `//tools/dedup`
(4a7522247, 2026-11-02). No trace was found of 25.27b, 25.27c and 25.27d.

Queued 2026-10-19. Runs on Gemini via agy/foreman, as already reassigned.
The threshold and the allowlist come back to russ before commit. It pairs
with 25.45 (mechanize what reviewers keep finding).

russ: "let's schedule some time to investigate mechanical tools for
measuring code duplication. I've seen several cases where there's clearly
duplicate code in our codebase, and I want to catch that without relying
on AI or human review and prompt the code author to refactor instead of
duplicate." The 2026-10-11 plan was a single investigation and gate. It is
superseded by the split below (2026-10-19).

russ, 2026-10-19: "I'd like to be maximalist here. Parallel types, identical
function bodies, copied _expressions_ (whitespace doesn't matter), etc. Open to
more ideas too."

Scope: C++ only, that is `dcfs/` and the C++ test and tooling code. russ,
2026-10-19: "No. We don't care about style for languages we don't ship. This
is why I demanded that the test and tooling code be written in C++. Python is
a bit of a wart, but I may call for a rewrite there too eventually." So shell,
Python, Starlark, TLA+ and docs are out of scope.

Evidence (backlog analysis, 2026-10-19): production C++ copied-line duplication
is 0.4%. The leak is reinvented helpers: 10 of 342 findings. So the detectors
target reinvention and parallel shapes as well as copied lines.

Split by detector, one review round each. The gate: a `small` test whose
baseline only shrinks. New clones fail it and name both sites; existing ones
go on a shrink-only allowlist. Fuzzy detectors are advisory until they are
precise enough to gate. The threshold and the allowlist come back to russ
before commit.

Backlog slot (2026-10-19): M0, in the order 25.27-0, 25.27a, 25.27b, 25.27c,
25.27d, moved earlier on 2026-10-19 to right after 25.58, 25.63 and 25.64
(russ: "move the general duplicate-code detection earlier. No need for the
bespoke macro one since it will be subsumed by the general one. ... just make
sure the general one covers macros too."). The pool resets 2026-10-23 20:07
PDT. Requirement added to 25.27a: detection covers macros. Preprocessor
definitions are compared before expansion, so a `#define` pasted into a
second file is reported (the history: `DCFS_TEST_CONCAT` was born file-local
in 1.3, pasted into six more test files through 12.2b, moved verbatim into
`dcfs/testonly` by 25.1 and approved as-is in 25.58).

- **25.27-0 Prior art (read-only, first).** russ, 2026-10-19: "is there prior
  art we can reuse?" Run on Gemini via foreman `--single --read-only` once
  25.48 lands. Already enabled in `.clang-tidy`: `abseil-*`, `modernize-*`,
  `bugprone-branch-clone`, `misc-redundant-expression`. Evaluate:
  1. Clang's `alpha.clone.CloneChecker` (static analyzer, in the pinned clang
     22.1.8, off; marked "Enable only for development"): AST subtree hashing,
     renamed clones, suspicious copy-paste. Its findings and false-positive
     rate on dcfs.
  2. PMD CPD and jscpd as C++ token-clone options, measured against
     CloneChecker: runtime and packaging cost (CPD needs Java, which the TLA+
     tooling already pins; jscpd needs Node).
  3. `readability-magic-numbers` and `cppcoreguidelines-avoid-magic-numbers`
     (in the pinned clang-tidy, off because of the syscall layer): counts
     outside the syscall layer; candidate: on there, through a per-directory
     `.clang-tidy`.

  Output: which of 25.27a-d reuses what, and what remains custom (header-
  constant literals, one wrapper per syscall, per-diff similar-symbol
  suggestions).
- **25.27a AST engine.** libclang from the pinned LLVM toolchain, hermetic in
  Bazel. Hash the AST subtrees of expressions and statements above a size
  threshold: exact, and with identifiers and literals abstracted (copied
  `_expressions_`, whitespace does not matter). Identical or near-identical
  function bodies after local renaming, and gapped clones (a copy with
  statements inserted or changed).
- **25.27b Constants and literals.** Numeric literals equal to a system-header
  constant (`kBtrfsMagic`); repeated literals without a named constant;
  equal-valued, similarly named constants; duplicate string literals.
- **25.27c Parallel types and reinvented helpers.** Same-shape structs; wrappers
  of the same resource (`Fd` and `FileDescriptor`); identical strong types;
  more than one wrapper per syscall; clang-tidy `abseil-*` and relevant
  `modernize-*` checks, plus matchers for hand-rolled `StrJoin`, `c_find` and
  `StrSplit` (the swaps in `docs/abseil-utilities.md`); test bodies that differ
  only in literals (parameterize them).
- **25.27d Per-diff advisory.** For each new function or type in a diff, the
  three most similar existing ones, shown to the author and the fact-check
  reviewer. Advisory, not a gate.

### 25.27a-IR LLVM IR similarity (Q, open)

Amendment (russ, 2026-10-24: "Agreed to LLVM IR similarity, and
assertion-free matchers."; clerk batch 64). A second deterministic engine
after the AST engine (25.27a), named 25.27a-IR, LLVM IR similarity: compile
each function to optimized LLVM IR with the pinned clang and compare.
MergeFunctions-style identical-IR detection, plus the IR similarity analysis
behind the IROutliner, finds the same logic written differently. Embeddings
become an advisory last pass after both engines (F40 and F41 measure it).
Survey first (`rule-survey-and-name-mechanism`).

Q, open; F61 now orders the IR survey before the AST implementation.
The AST implementation stays in-process Tooling (25.160e), not a JSON
AST dump. F132 adds russ's words (2026-10-24): "When we start working
on code deduplication using the LLVM IR, let's also explore embedding
models that are IR-specific (IR2Vec, ProGraML, Inst2Vec) to see if we can
leverage it to find similar matching code too."
Survey each project's papers and docs first: licence, maintenance,
LLVM 22 support, Bazel build and F115's one-copy rule. Measure on the
same duplicate cases against deterministic IR similarity and 25.27-exp's
text embeddings (F57); no runtime or weights without evidence of a win.

Amendment (2026-11-02, Milner): upstream deleted `llvm-sim`,
`IRSimilarityIdentifier` and the IROutliner in llvm-project commit 1cf3b70d
(merged 2026-07-31; 22.x and 23.x still ship them, 24.x will not). The IR
engine ends on our own matcher over textual IR (F427 slice 3); see
`docs/plan/notes/dedup-plan-2026-11-02.md`.

Owner: Gemini via foreman for 25.27-0; not assigned for a-d (the orchestrator
chooses). Dependencies: 25.48 for 25.27-0. Not before the reset.
Reassigned (russ, 2026-10-17: "Sure"): to Gemini through agy, in lane-8
after 25.32b and the dashboard's SLOC tool, under process.md rule 4
(write work, reviewed by the orchestrator); the gate's threshold and any
allowlist come back for review before they are committed.

Further copies recorded 2026-10-19 (orchestrator's proposal, clerk batch 43,
from the Gemini survey and the 25.53 review), for this step to fold in:
`dcfs/testonly/process.cc` (`RunCommand`), `dcfs/umount_helper.cc`,
`dcfs/testonly/files.h` (a third `ReadAll`), `bench/process.cc`,
`test/qemu/guest/guest.cc` and `fork_split.h`.

### 25.27-emb Embedding-model line (russ, 2026-10-21; F23; dedup effort)

russ, 2026-10-21: "let's also include embedding models as a consideration. A
small, CPU-only model could be run under Blaze in CI." And: "In general, I
want mechanical gates that are deterministic, but am also open to embedding
models that are AI. In certain circumstances, they can even be made
deterministic :)". russ, 2026-11-01: "Yes I still want it". Plan, and the
evidence so far (`docs/plan/notes/embeddings-benchmark-2026-10-24/`): no
model has earned a runtime (F65). Owner: Milner (dedup). Order in
`docs/plan/notes/dedup-plan-2026-11-02.md`.

- **25.27-det Deterministic embedding gate.** Only if a measurement below wins.
  A small CPU-only model as a Bazel test: weights pinned by sha256 as a
  hermetic external, one inference thread, CPU dispatch pinned, int8 or
  rounded embeddings, a margin band around the threshold, a golden of known
  pairs, one Bazel action per source file (content caching). Ranking: (1)
  integer-only inference (I-BERT style), with a test that the scalar and SIMD
  paths agree byte for byte; (2) strict scalar float (`-ffp-contract=off`,
  fixed summation order, own exp and tanh); (3) QEMU TCG (10 to 50 times
  slower; russ: "if it's not too slow, then maybe ok?"). Not a gate until
  byte-identical score bytes are shown across runs and on two different CPUs.
- **25.27-F57 Duplicate code against the engines.** Re-run use 0 against the
  AST engine (25.27a) and the IR engine (25.27a-IR). Margin: precision@20 of
  50% or more on pairs both engines miss. F132 adds the IR-specific models
  (IR2Vec, ProGraML, Inst2Vec) to the same comparison.
- **(a) Rule retrieval per hunk.** Embed each anchored rule and each changed
  hunk and pick the applicable rules, so decomposed reviews for small models
  are generated. Conditional on a new measurement: the benchmark's best model
  gave recall@30 +7.3 points against the margin of 10 (use a).
- **(b) Clustering `review-findings.tsv`** to find recurring finding classes,
  the best candidates for new gates. Needs a model that earns a place.
- **(c)** The "rule is homed once" check catching paraphrased restatements
  (use c). **(d)** Stale comments flagged as a reviewer hint. **(e)**
  Near-duplicate plan steps when the clerk adds one. **(f)** Clustering CI
  failure output. All lower; each waits on a model that earns a place.

Steps (a) to (f) were agreed 2026-10-21 (`opencode-pending-2026-10-21.md`).

## 25.28 Periodic SQLite WAL checkpoints tied to sync_interval (russ, 2026-10-12)

Under continuous read loads, WAL checkpoint starvation can occur because
no mutations trigger write transactions and readers hold locks.
On request arrival, if `opts_.sync_interval` has elapsed and no sync
point is due (`!SyncDue(now)`), run `sqlite3_wal_checkpoint_v2` with
`SQLITE_CHECKPOINT_PASSIVE`, which folds committed frames back into the
main database without blocking readers or requiring timers (a permitted
exception to the "no timers" rule per russ, 2026-10-12). If a sync point
is due, `SyncBackingNow` performs the sync point and updates
`last_wal_checkpoint_ = last_sync_`. Completed in 3a0785a.


## 25.9b Finish "no intentional crashes" (review of Gemini's 25.9, 2026-10-16; protocol agent)

The 2026-10-16 review of 25.9 (which went in unreviewed) found the
conversion incomplete and some of it wrong. Test first for every item.

1. **A setgroups fault test.** The credential switch's `setgroups` failure
   path has no fault test; add one with the link-time `--wrap` fakes.
2. **Banned symbols.** `abort`, `exit` in the daemon, `CHECK*`,
   `LOG(FATAL)`, `assert` and `std::terminate` go in the banned-symbols
   gate for production code, each existing use converted or listed with
   russ's approval (no-intentional-crashes rule).
3. **Delete unreachable null checks** added by 25.9 where the type or the
   caller already guarantees a value.
4. **INIT cannot refuse.** When INIT fails in a way the kernel offers no
   refusal for, the daemon calls `fuse_session_exit` and leaves, rather
   than carrying on half-initialised.
5. **No `g_fuse_session`.** Remove the mutable global; `SessionLoop` checks
   the poisoned state itself (style 1.6b, the poisoned-subsystem pattern).
6. **Nonzero exit when poisoned.** A daemon that stopped because the
   backing was poisoned exits nonzero, and a test asserts it.
7. **One poison guard.** A single guard on the way into every backing
   wrapper, and a test that walks every wrapper and shows it refuses once
   poisoned (the 49-site sweep's list is the inventory).
8. **ForkSplit.** Revert the void-parent branch added to
   `dcfs/fork_split.h` under 7.2/7.4 (test-only code in production) and fix
   `cov_fork_fixture` in its own test code instead.
9. **FORGET double reply.** The FORGET path logs and replies twice on one
   error path; one reply, one log line, with a test.
10. **Docs.** style.md 1.6/1.6b, design.md and the README's log-message
    table match what the code does.

## 25.28b The sync interval bounds the cache's durability lag (russ, 2026-10-16; protocol agent, after 25.9b)

Merged 2026-10-18 (9d6468d3).

Replaces 25.28's separate WAL-checkpoint clock (reviewed: it never runs
under writes, because each sync point resets its clock without
checkpointing, and its premise, reader starvation, does not hold for a
single-connection daemon). russ's reason for approving the original stands
and is the step's purpose: fills and phase-3 commits are written under
SQLite's synchronous=NORMAL and stay unsynced until the next kSync commit
or a 1000-page autocheckpoint, so on a read-mostly server a power cut can
discard a long stretch of cache work, which recovery then re-reads from
the backing, spinning disks up. The step: at each sync point, and on the
same cadence when only unsynced cache commits are pending (no dirty
backing state), the cache's WAL is made durable (fsync, then a PASSIVE
checkpoint); 25.28's MaybeCheckpointWal, last_wal_checkpoint_ and its
request-arrival trigger go (one mechanism, the sync point); the false
"approved exception to the no-timers rule" comments go; the
WalCheckpointed event gets its row in formal/README.md's event table; the
TLA+ durability abstraction (12.14) gains the bound ("a power cut loses at
most one sync interval of cache commits") as a checked property; a
power-cut guest test shows fills older than one interval survive and
younger ones may not; README and design.md say it; the unreachable
SQLITE_BUSY swallow and the closed-connection early return in
Connection::Checkpoint go, and its test-only out-parameters and unused
modes with them. Cancellation: the flush is a backing-free step but sits
at a request boundary; keep it off the request path (the sync point's own
place) so no user request waits on it.

**As built (step-25.28b, 2026-10-18, before its merge).** Two of russ's
rulings changed the step as written above.

- **The durable point is a WAL fsync, not "fsync, then a PASSIVE
  checkpoint"** (russ, 2026-10-17, on FSYNC's cost: "2 fsyncs at most").
  `sqlite3::Connection::MakeDurable` fsyncs the WAL through SQLite's
  `SQLITE_FCNTL_JOURNAL_POINTER` and the file's `xSync`, only when
  `CommittedSinceDurable()` (SQLite's data version) says something
  committed since the last one. A checkpoint would add a database fsync
  and a WAL-restart header fsync. SQLite's 1000-page autocheckpoint is the
  only routine checkpoint; a clean shutdown truncates. `Connection::
  Checkpoint` is the shutdown's TRUNCATE alone (the passive mode, the
  SQLITE_BUSY swallow, the closed-connection return and the out-parameters
  are gone).
- **FSYNC and FSYNCDIR are sync points that run no syncfs** (russ,
  2026-10-17, Q1: "A client asking for FSYNC doesn't expect a syncfs";
  wording corrected 2026-10-18: they are a file's sync points, the
  periodic one is the periodic sync point). They pass the
  backing fsync through and make the cache's durable point before the
  reply: no syncfs, no ClearDirty, and the interval's clock is not reset.
  The litmus outcomes the backing allows after an fsync are pinned as
  non-guarantees (`formal/no_stronger/*.cfg`).
- **The periodic sync point** runs at the first request at least one
  interval after the last, dirty or not: its backing half (syncfs, then
  ClearDirty) only if the dirty set may be non-empty, then the durable
  point after the request's reply and before the next request
  (`DirCacheFS::FinishSyncPoint`; FORGET and BATCH_FORGET finish it too).
  25.28's `MaybeCheckpointWal`, `last_wal_checkpoint_` and its trigger are
  gone. With no timer the bound holds at requests only
  (`limitations/durability_idle.cfg`); 25.28c adds the timer.
- **The model**: `formal/durability.tla` (the clock; `BoundAtRequestEnd`,
  `LostOnlySinceSync`, `FsyncedDurable`; limitations for a failed durable
  point and for idle; known bugs for the code before 25.28, 25.28's, and
  an FSYNC that skips the durable point), and `dcfs.tla`'s `CacheDurable`
  and `FsyncDurable` with the action property `FsyncedCacheDurable` (the
  `fsync_skips_durable_point` known bug). Guest tests: `fault_power`'s
  `lag` and `lagclean` scenarios, `sqlite_durability` around an FSYNC's
  and a periodic sync point's durable points.
- **A failed durable point** (the Opus review's S1/S2): logged at
  WARNING at a sync point, `EIO` to an FSYNC or FSYNCDIR, and not repaired
  by a later one, since Linux reports a writeback error once
  (`Documentation/filesystems/vfs.rst:718`, Linux v7.3-rc7) and SQLite's
  recovery stops at the gap. The docs say a power loss can then take
  every later commit, dirty marks included, until a power loss or a clean
  shutdown's TRUNCATE checkpoint (a same-boot crash and restart keeps the
  on-disk gap);
  `durability.tla`'s `failed` stays set until `PowerLossAndRestart`.
  25.28d's poison replaces this.
- `dcfs.sync_interval_sec` must be positive and finite as a duration:
  the converted `absl::Duration` is checked, so 1e300 (infinite) and
  1e-300 (zero) are refused as 0, negatives, NaN and inf are.

Decisions with an alternative: the durable point after the reply rather
than before it (the request whose sync point it is does not wait; one
that arrives meanwhile does), and a failed FSYNC's durable point modelled
as setting the same sticky `failed` as a sync point's (`FsyncFails`),
rather than only replying `EIO`.

Note from 25.28b's re-review (clerk batch 12, 2026-10-18): the branch was
rebased onto 0068a1ba (not current main) and kept the citation
`fs/fs-writeback.c:64 (Linux v7.3-rc4)`. It must be re-verified at v7.3-rc7
when it is rebased again.

## 25.28d A failed cache fsync poisons the cache (russ, 2026-10-17; after 25.28b)

Linux can drop pages a failed fsync could not write and report success to
the next fsync, so after one failed WAL fsync a later commit can look
durable while an earlier frame is missing, and SQLite's recovery stops at
that gap. russ: "I care about a simple codebase in addition to all the
other properties. What we're talking about here should be extraordinarily
rare. Let's do a blanket poison." No in-process reinitialisation (the
kernel holds inode numbers that live in the database).

- When the cache's WAL fsync fails (a durable point, or a phase-1
  synchronous commit), the request gets EIO, dcfs renames the cache
  database's files aside (`dcfs.db` -> `dcfs.db.poisoned`, and its
  `-wal`/`-shm` likewise; russ: "Maybe rename it to a .poisoned file for
  forensics at a later time"; an older `.poisoned` set is replaced) so the
  next start cannot recover a gapped WAL, and the daemon ends with a
  non-zero status, logging where the files went. It ends by a failed
  Status returned all the way up to and from `main()`, not through a
  poisoned path (25.9's backing door and its poisoned shutdown are
  removed: a failed credential restore calls `_Exit`) and not by a crash
  call. russ, 2026-12-17: "because the runtime state of the program isn't
  corrupt (e.g. we're still the right user) we can do this by returning
  all the way up to and from main(). So no _Exit or exit() call. Only a
  chain of failed Status." The next start creates a fresh database (the
  first-mount path). A failed rename is logged; nothing more is tried.
- Test first: a `--wrap` fault on the WAL's fsync; the EIO, the renamed
  files, the non-zero exit, and a clean start afterwards.
- The model: a durable point may fail only by ending the run with the
  cache discarded (no recovery from it); docs say so.

Owner: dcfs-protocol, small.

**Split into reviewed slices (backlog order, russ, 2026-10-19: "Yes I approve
proposal 2 as a whole."; `process.md` `rule-reviewed-slices`).**
25.28d, 25.28f and 25.28c each split into model and tests (red) first, then
the code: the model halves in M1's gap-proving order (25.28d, then 25.28f.1's
measurement as its own investigation, 25.28f, 25.28c with `ClockTest`), the
code in the same order, with 25.10c before 25.28c's code. 25.28e follows
25.28d. `limitations/durability_idle.cfg` is violated today and is retired
by 25.28c.

## 25.28e Durable cache for O_SYNC and O_DSYNC opens (review S5 on 25.28b, 2026-10-18; after 25.28d)

Milestone M1, after 25.28d (russ, 2026-10-19: "Yes, and yes.").

Passthrough O_SYNC, O_DSYNC and RWF_SYNC writes are durable on the backing
without a FUSE_FSYNC (fs/backing-file.c:95, 227; fs/fuse/passthrough.c:74,
v7.3-rc7). So a client's synchronous write can be durable on the backing
while dcfs's cache has not yet reached its durable point.

- Before replying to an OPEN or CREATE with O_SYNC or O_DSYNC, make the
  cache durable (a WAL fsync), so the cache is no less durable than the
  backing for the writes that open allows.
- Test (fault_power, C++ guest test): create a file with O_SYNC, and one
  with O_DSYNC; write; cut power without FSYNC; after recovery the file's
  NFS handle (inode identity) still resolves. Fails first on the current
  code.
- Model: the durable point on a sync OPEN/CREATE in `dcfs.tla`, with a
  `formal/known_bugs/` variant that skips it.

Owner: dcfs-protocol.

## 25.28f The periodic sync point fsyncs its dirty directories, not the backing's syncfs (russ, 2026-10-18; done; owner dcfs-protocol)

Status, checked 2026-12-28: done 2026-12-24 with row F3061 (9b5f41e2b); how a
sync point makes the backing durable differs by filesystem (`docs/design.md`).

Milestone M1 (russ, 2026-10-19: "Yes, and yes."). Its model and tests
come before its code; 25.28f.1's measurement is its own investigation.

russ, 2026-10-18: "our periodic writeback should sync the database, not the
filesystem the database is on ... I'm expecting us to run syncfs only one
time: when the user runs syncfs on us."
russ, 2026-10-18, on the options: "Yes. Do option 1."

Today the periodic sync point runs syncfs on the backing, then ClearDirty,
then the cache's durable point (one WAL fsync).

Decided design (option 1). The periodic sync point does, in order:

1. For each directory D in the dirty set, fsync D on the backing. If that
   fsync succeeds, ClearDirty(D). A failed fsync keeps D's mark.
2. Make the cache durable (the WAL fsync, or a database checkpoint).

Why: a dirty mark says a mutation in D may not yet be durable on the backing.
Clearing it needs D's entries durable, and a directory fsync gives exactly that
on ext4, xfs and btrfs. syncfs also writes back unrelated data (client file
data through passthrough), so it does more I/O than the guarantee needs. The
point does I/O only when something was mutated, so an idle or read-mostly
daemon never spins up a disk, and dcfs behaves like the backing, only faster
(`docs/design.md`, "Behave like the backing").

- syncfs runs only where the kernel asks for it: FUSE_SYNCFS (a client's
  syncfs(2) or sync(2)) and, if the design needs it there, a clean unmount.
- The dirty set is cleared only after the backing made D durable: by the
  periodic point's fsync of D, by a SYNCFS the client asked for, or by a clean
  shutdown, plus any narrower clearing the model's regimes make legitimate.
  The model states each one.
- Between sync points the dirty set grows with the directories mutated. After
  a power loss, recovery re-probes those directories. The bound is what the
  backing itself could have lost.
- Terms (russ's 2026-10-18 ruling, recorded in `docs/plan/log.md`): FSYNC and
  FSYNCDIR are sync points of a file. They are not syncfs points. The periodic
  sync point is no longer a syncfs point after this step.
- Rejected, recorded: clearing only on a client's syncfs or a clean shutdown
  (the dirty set and recovery grow between them); keeping syncfs (unrelated
  writeback).

**Measurement sub-step 25.28f.1, before the design is final** (russ, 2026-10-18:
"is per-directory fsync slower than syncfs?"). The design above is decided;
the benchmark checks its cost, and the result goes in a note under
`docs/plan/notes/`.

- Benchmark the periodic sync point on ext4, xfs and btrfs with 1, 100 and
  10,000 dirty directories and dirty client file pages in the backing page
  cache: per-directory `fsync` against one `syncfs`.
- The deciding measures are the counts that
  [sync-point-counts](/docs/plan/notes/sync-point-counts-2026-11-07.md),
  section 1, marks exact (russ, 2026-11-07: "Remember, it must not be load
  dependent"; and, asked whether that covers every performance report, "Only
  deciding measures": a measure that decides a design or gates a merge is an
  exact count that host load cannot move; wall-clock time may be reported but
  never decides). ext4's `syncfs` flush count is not exact: it is reported,
  with the bound the note reads from the source, which the run checks. Counts
  the note does not trace to the source, such as `REQ_META` bios and metadata
  sectors on btrfs `syncfs`, are reported, not deciding.
- The guest has one vCPU; the cases (overwritten client data, the two
  mutation mixes) are the note's section 4.1, step 4.
- Setup, the capture through tracefs and the fail-closed checks are those of
  [sync-point-counts](/docs/plan/notes/sync-point-counts-2026-11-07.md),
  section 4; this entry does not restate them. Two runs of each case must give
  identical exact counts.
- Verify the kernel paths traced in
  [sync-point-counts](/docs/plan/notes/sync-point-counts-2026-11-07.md): on
  ext4 and xfs the first directory `fsync` commits the running journal
  transaction or CIL sequence (`1` commit or log force -- `2`
  `xfs:xfs_log_force` events -- and `1` `REQ_FUA` commit/iclog bio for all `N`
  directories, plus `0` or `1` `REQ_FUA` journal-superblock bio on ext4 when
  `jbd2:jbd2_update_log_tail` fires), so the remaining `N - 1` calls do no I/O;
  on btrfs each directory `fsync` syncs its log tree (`N`
  `btrfs:btrfs_sync_log_enter` events, `N` `REQ_PREFLUSH` and `N` `REQ_FUA`
  bios, or `1` full transaction commit if an unlink or rename forces one).
- If btrfs's per-directory log-tree syncs are too costly at large counts, fix
  within the design (ordering, spreading the fsyncs over periods) before any
  `syncfs` fallback.
- 25.28f.1 measured it (`docs/plan/notes/sync-point-cost-2026-11-10.md`):
  arm A costs `N` log syncs and `2N` barrier bios on btrfs, against arm B's
  `2`. Ordering cannot help: each btrfs directory `fsync` syncs the log tree.
  Spreading is rejected (Brooks, 2026-11-14, with Main): fsyncing at most `K`
  directories a period lets the dirty set, and so recovery, grow without
  bound under sustained mutation. **25.28f.2** gathers the evidence for a third
  arm, C: on btrfs the periodic sync point commits the running transaction
  (`BTRFS_IOC_START_SYNC`, then `BTRFS_IOC_WAIT_SYNC`) and clears every dirty
  mark the commit covers. It reads the kernel source for whether that commit
  writes back unrelated client data without `flushoncommit`, and counts arm C
  exactly at `N` = 1, 100 and 10,000. A transaction commit is filesystem-wide,
  so adopting arm C departs from russ's words ("sync the database, not the
  filesystem") while keeping their reason; btrfs commits on its own every 30 s
  (`fs/btrfs/fs.h:307`, `BTRFS_DEFAULT_COMMIT_INTERVAL`, Linux v6.18), so arm C
  is an early commit the backing makes anyway. The decision is russ's, put to
  him with 25.28f.2's counts and citations.
- **Decided: arm C on btrfs** (russ, 2026-11-14, choosing "Arm C on btrfs"
  over keeping arm A everywhere and over arm A with C past a threshold).
  25.28f.2 measured it (`docs/plan/notes/sync-point-cost-2026-11-10.md`,
  "Arm C on btrfs"): 1 commit and 2 barrier bios at `N` = 1, 100 and 10,000,
  and 0 client sectors, against arm A's `2N` barriers (not countable at
  10,000) and arm B's 8,192 client sectors. A btrfs commit writes back client
  data only under `flushoncommit` (`fs/btrfs/transaction.c:2133`,
  `btrfs_start_delalloc_flush`, Linux v6.18). So on btrfs the periodic sync
  point is `BTRFS_IOC_START_SYNC` then `BTRFS_IOC_WAIT_SYNC` on the backing
  (transid T); ext4 and xfs keep the per-directory `fsync` (one journal
  commit or log force and one FUA bio at any `N`).
- **What a commit may clear.** A successful wait for T clears only the marks
  whose state T commits, under the BeginSync/ClearDirty guards: directory
  rows (entries and directory attributes) whose mutations finished before the
  `START_SYNC` call. It does not clear:
  - a mark set by a mutation still in flight across
    `btrfs_attach_transaction_barrier` (`fs/btrfs/ioctl.c:3103`,
    `btrfs_ioctl_start_sync`, Linux v6.18): that mutation may land in T + 1;
  - a regular-file row whose cached size or times can depend on data not yet
    written back. Without `flushoncommit` the commit does not flush delalloc
    (`fs/btrfs/transaction.c:2133`, `btrfs_start_delalloc_flush`, Linux
    v6.18), so the committed inode item can keep the
    old `i_size`, and clearing the mark would leave a stale cached size after
    a power loss (Hamming's 25.28f.2 review, round 1). Such a row stays dirty
    until that file is made durable by its own `fsync` (or a client's), or by
    a SYNCFS. A born-dirty row of that file (one set by its create since the
    row was last cleared) also waits until the entry of its parent naming it
    is durable: a file's `fsync` need not persist its parent's entry
    (`fsync(2)` promises the entry only with the directory's `fsync`, and
    the model takes no such promise from any regime, though btrfs keeps
    it: `formal/dcfs_sync.tla:FNameDurable`), so clearing on it alone could keep a clean row for a file a power
    loss drops (the model's `FNameDurable`; known bug
    `sync_born_row_on_file_fsync`).

  If either ioctl fails, every mark stays. Arm A has the same regular-file
  question (a directory `fsync` does not make a file's data or size
  durable), so the model step states, for every backing regime, which row
  kinds each sync arm may clear.

Consequences to design and model in the same change (AGENTS.md, "The
protocol has a model"):

- `docs/design.md`: the periodic sync point, which filesystems take arm A
  (per-directory `fsync`) and which arm C (btrfs: `BTRFS_IOC_START_SYNC`,
  then `BTRFS_IOC_WAIT_SYNC`) and why, and the rule that a mark clears only
  after the step that makes its state durable (above, "What a commit may
  clear").
- **The model step comes first, as its own commit range, before any code**
  (russ, 2026-11-14: "Model first. Always model first. Anything we don't
  have a model for is a gap."). Today `formal/dcfs_sync.tla` models the sync
  point's syncfs as one `SyncBarrier` ("every backing write so far is
  durable"), so the model cannot say which step persists what. Because of
  that, the per-directory design missed the dirty set's regular-file rows
  (`cache::BeginAttrChange`, `BeginXattrChange`, `BeginAttrChanges`:
  setattr, writable opens, fallback writes, fallocate, xattrs) until russ
  asked. The model step:
  - models the backing's durability per object and per kind: a directory's
    entries, an inode's metadata (mode, owner, times, xattrs), and a regular
    file's size and data, extending `dcfs_base.tla`'s crash regimes
    (`Reorder`, `DirFsyncPersistsFiles`) rather than replacing them;
  - gives each sync step the kinds it persists, per backing regime: a
    directory `fsync`, a file `fsync`, the journal commit or log force that
    the first `fsync` triggers on ext4 and xfs, the btrfs transaction commit
    (arm C, with and without `flushoncommit`), syncfs, and the kernel's
    FSYNC and FSYNCDIR;
  - guards ClearDirty so that a row clears only when the step taken
    persisted every kind the row stands for, with a mutation in flight
    across the step keeping its mark, and a failed step keeping every mark
    (interacting with 25.28d);
  - leaves the open choice for a written file's row as a constant: `fsync`
    that file at the sync point, or keep the row dirty until a client's
    fsync or syncfs, or a clean shutdown. TLC shows each choice's
    properties, and the bound on the dirty set and recovery, before russ
    chooses;
  - adds one `formal/known_bugs/` variant per tempting shortcut: clearing a
    file row on a directory `fsync`, clearing a written file's row on a
    btrfs commit without `flushoncommit`, clearing a row whose mutation
    straddled `btrfs_attach_transaction_barrier`, and clearing without the
    step;
  - updates the `tools/repo_shape_models.txt` row of the component it
    changes, and names the trace events the code will emit for its
    `*Trace.tla` (trace validation follows with the code).

  The fault_power scenarios and the ClockTests follow with the code.
- The five guest tests that drive the periodic point with `date -s` change
  with it: `fault_ace.sh:188`, `fault_power.sh:430` and `:613`,
  `sqlite_durability.sh:294`, `syscall_traces.sh:416`.
- Test first: a fake backing that records calls shows the periodic sync point
  issues one fsync per dirty directory, clears each only after its fsync
  succeeds, issues no syncfs, and that FUSE_SYNCFS still issues one; a
  directory whose fsync fails keeps its mark. On a btrfs-regime fake backing,
  the point issues `START_SYNC` then `WAIT_SYNC` and no directory `fsync`,
  clears only the marks T committed, and keeps every mark when either ioctl
  fails. It fails on the current code.

Interacts with 25.28c (the interval clock), 25.28d (a failed fsync poisons
the cache) and 25.28e (O_SYNC and O_DSYNC opens). Ordering: after 25.28b
merges.

## 25.28g Spin-ups are modelled (russ, 2026-11-16)

russ, 2026-11-16: "I realized that an atime update that triggers a dirty
writeback will spin up the drive after having only accessed metadata, which
is not the intent with dircachefs. I understand that to behave like the
backing we need to do it if atime is enabled, so fine (we should document
this surprise and recommend using noatime, but we _should_ still support
filesystems that have atime or relatime). However this surprising case
should have come up sooner. I think the thing we're missing is a formal
model of spinups."

The model checks the promises of README's opening paragraphs, its "reads
nothing from the backing disk" paragraph and its limitations, and of
`docs/design.md`'s "Keep spun-down disks asleep for metadata work" and "One
spin-up per directory". It adds a device to the protocol model in
`formal/`: the device is spun or idle, an idle timeout may idle it when no
I/O is in flight, and any backing I/O while it is idle is a spin-up. Backing
I/O is a backing syscall that misses the kernel's page, inode or dentry
caches, the kernel's writeback of a dirty inode or page, the backing's
journal commit while something is dirty, dcfs's sync point steps (an fsync,
a syncfs) and recovery's re-reads. The cache database's I/O is on the SSD
and never counts. The kernel's writeback is the event 25.28f's model calls
KernelWriteback; `spinup.tla` calls its own step `KWriteback` and assumes
25.28f's clock off (formal/README.md, "Spin-ups").

The four questions:

1. With noatime, does a workload of only metadata requests that dcfs
   answers from its cache (lookup, getattr, readdir, readdirplus, readlink,
   getxattr, listxattr, access on cached entries), dcfs's own sync points
   and timers included, cause no spin-up?
2. With atime or relatime, a witness: a read of a file served from the page
   cache dirties the backing inode's atime, and the kernel's writeback then
   spins the device up. Does any request dcfs answers from its cache, with
   no file read, update a backing atime (a directory's on readdir, a
   symlink's on readlink)? Which kernel symbol decides it?
3. One spin-up per directory: does the first listing spin the device up at
   most once, and later cached requests in it never?
4. After a power loss, what bounds the spin-ups of recovery's re-reads, in
   terms of the rows it must re-check?

And a design question for russ, not decided here: today an atime mark
committed at normal durability can be lost to a power loss while the
backing keeps the new atime (25.28f's AtimeMarkDropped). russ asked: "maybe
we should set atime as unknown on a read instead?" The model has that
alternative as a model constant and compares both designs on spin-ups (a
getattr after a read; after a power loss) and on staleness (no clean row
behind the backing's atime after a power loss).

russ chose it (2026-12-19): "Yes" to "access time unknown on read"; and for the
crash hole the model found (a reader's close lost while dcfs was down), recovery
delivers the missed close late: "Effectively, reconstruct as much state as
possible after a crash." The model is on branch simplify-held-attrs-model-wip
(held_inodes, LateClose).

Follow-ups the model drives:

- README.md's limitations: on a backing mounted with atime or relatime,
  reading a file, even from the page cache, can spin the disk up later
  through the kernel's writeback of its atime; recommend noatime (this
  step's last commit).
- Whatever the model finds against the promises: each finding becomes a
  followups row with its trace, and the code or the docs change in a step
  of its own, test first.
- The atime design (unknown on read, or the mark as today), once russ
  chooses: `docs/design.md`, "Access times", the code and the model.
- One writeback step: merge `spinup.tla`'s `KWriteback` with
  `dcfs_sync.tla`'s `KernelWriteback`. Not merged when 25.28g rebased onto
  25.28f, since the two tests differ: `KWriteback` runs whenever the
  kernel holds anything dirty (`kdirty`, with no guard on `running`) and
  only counts a spin-up; `KernelWriteback` runs only for F's young write
  or setattr (`fm.young`) and only when `running = None`, and makes F's
  attributes durable (`ForceKinds`). One step needs the two reconciled
  and every spin-up and sync count rerun.

What the model found (formal/README.md, "Spin-ups"), each a follow-up of
its own, test first, with the witness that shows it today:

- Under noatime a cold open's atime-only mark, once past the dirtytime
  expiry, drives a sync point whose `syncfs` flushes the idle disk; nothing
  of the backing's changed. Witnesses:
  `limitation_spinup_noatime_open_sync_test` and
  `spinup_choice_code_meta_test` (the code's design against
  `spinup_choice_unknown_meta_test`, which holds).
- The clean shutdown's `syncfs` (`backing::FinishRun`) flushes an idle
  ext4 disk though nothing is dirty (ext4's `ext4_sync_fs` sends the
  barrier once the journal's transaction is committed). Witness:
  `limitation_spinup_shutdown_test`.
- Under relatime the population's `getdents64` stamps D's access time
  (`iterate_dir` calls `file_accessed`), and its writeback spins the disk
  up a second time for one directory, against design.md's "One spin-up per
  directory". Witness: `limitation_spinup_dir_relatime_test`.
- The population could open D with `O_NOATIME` (dcfs runs as root, so
  the owner check passes): design.md already stamps directories in the
  cache only, so the backing's stamp is the population's alone, and the
  second spin-up above would go. Witness: the same
  `limitation_spinup_dir_relatime_test`, which would then hold.
- STATFS always calls the backing (`DirCacheFS::Statfs` through
  `backing::StatFilesystem`'s `fstatvfs` of the mount's descriptor),
  cached or not. Whether that reads the disk is each filesystem's statfs
  (ext4's `ext4_statfs`, xfs's `xfs_fs_statfs`, btrfs's `btrfs_statfs`);
  the model has no statfs. Witness: none yet; the follow-up reads those
  symbols and adds the request to `MC_spinup_meta.cfg` if any can read.

Owner: dcfs-protocol.

## 25.28c An idle daemon reaches its sync point: a one-shot timer, modelled (russ, 2026-10-17; after 25.28b)

25.28 built the "periodic" checkpoint as a clock check on request arrival,
so an idle daemon never reaches a sync point: its last interval's commits
stay losable until the next request (25.28b's model states the bound only
at request ends; `limitations/durability_idle.cfg` shows the wall-clock
property violated). russ (2026-10-12) approved tying the checkpoint to
`--sync_interval_sec` as an exception to the no-timers rule; asked on
2026-10-17 whether a real timer is that exception, he answered "This
definitely needs to get added to the formal model too", and confirmed:
"same intent".

- **The timer:** a one-shot `timerfd`, armed when something becomes
  losable or dirty with no sync point pending (a commit since the last
  durable point, a dirty row), to fire one interval after it; disarmed by
  a sync point that leaves nothing losable. `SessionLoop` waits on
  `/dev/fuse` and the timerfd together. When it fires between requests,
  it runs the periodic sync point (25.28b's shape: syncfs if dirty, then
  its one kSync commit). An idle, clean daemon never wakes, so disks spin
  down; the timer fires once after the last write.
- **The model, in the same change** (AGENTS.md, "The protocol has a
  model"): `durability.tla` gains the timer (armed, firing between
  requests) and the wall-clock property 25.28b's limitation config shows
  violated today (every commit a power loss may lose is younger than
  Interval, unless a sync point failed) becomes a real property, its
  limitation config retired into the model. `dcfs.tla` if the sync point
  between requests interleaves with anything it models.
- **Tests first:** a ClockTest in which commits are followed by no request
  and the injected clock passes the interval: a sync point runs (fails
  today); the guest `fault_power` lag scenario with an idle tail.
- **Docs:** design.md's "the one timed action" made true, the exception's
  comment at the timer naming russ's approvals (2026-10-12, 2026-10-17),
  README's idle limitation removed.
- Coordinate with 25.10's signal handling if it moves signals to a
  `signalfd` in the same loop.
- **Clock:** measure the sync interval on `CLOCK_MONOTONIC` (the timerfd
  too), not the wall clock: a backward step of the wall clock would suspend
  sync and durable points, while kernel writeback ages dirty data by jiffies
  (fs/fs-writeback.c:2033-2037, v7.3-rc7). Review finding S4 on 25.28b,
  2026-10-18; the orchestrator ruled it under "behave like the backing".
  Moving the interval to CLOCK_MONOTONIC stops the guest tests that drive
  the periodic sync point with `date -s` from driving it, so each needs
  another way to drive it. They are `test/qemu/guest/fault_ace.sh:188`,
  `fault_power.sh:430` and `:613`, `sqlite_durability.sh:295`, and
  `syscall_traces.sh:416` (`fault_power.sh:782` and `:785` step the clock
  back and forth and do not drive it).

Owner: dcfs-protocol, then an Opus review.
Related (clerk batch 12, 2026-10-18): 26.36's follow-ups suspect that
`write_test_ext4`'s I/O budget varies with the wall-clock sync interval,
because sync-point writes are counted by time. When this step lands, that
budget must be measured against the timer, not against the wall clock.

## 25.29 A pinned local copy of Google's style guides for reviewers (russ, 2026-10-17)

`docs/style.md` extends Google's C++, Python, Shell and Markdown guides but
only links them online: the style reviewer's definition never mentions them,
and Gemini's sandbox has no network. russ chose a pin over a live fetch: the
guide changes slowly, a bump shows its changes as a diff, and reviews stay
reproducible and offline.

1. Fetch github.com/google/styleguide at a commit with `http_archive` and a
   sha256 (third_party/google_styleguide/: BUILD overlay, README with the
   update procedure and the licence: CC-BY-3.0, verify from the archive).
2. Render cppguide.html, pyguide.md, shellguide.md and docguide/style.md to
   Markdown with the pinned pandoc as Bazel targets, plus one target that
   puts them in a stable place reviewers can read
   (`bazel build //third_party/google_styleguide:guides`, outputs listed in
   the README).
3. A small test that the rendered guides contain a few known section
   headings, so a bad render or an upstream move fails loudly.
4. docs/style.md cites the local copies next to the links; the style
   reviewer, reviewer, implementer and protocol agent definitions say where
   the local copy is and to read the relevant section rather than rely on
   memory; process.md's Gemini prompts point at it.
5. docs/licenses.md gets the row. The pin is bumped with the other pins
   (no timer), and a bump's diff of the guides is read for new rules.

Implementer, medium effort.

## 25.30 Every suppression carries its reason (russ, 2026-10-17) (merged 2026-10-17, de8bd57)

russ first asked, of a NOLINTNEXTLINE added in 25.9b, "what's the purpose of
ratcheting the allowlist if we just suppress?", then ruled: "I like the
nolint comments over a separate allowlist, since it acts as an apology for
breaking the style guide. However all nolint comments must have an
explanatory comment attached." So a deliberate exception is a NOLINT at
the site, with its reason; `tools/style_checks_allow.txt` is the legacy
backlog of findings to fix, which only shrinks and never gains a line.
Deliverables:

1. A gate in the style checks: every `NOLINT`, `NOLINTNEXTLINE` and
   `NOLINTBEGIN` in our code names its check(s) and has an explanatory
   comment on the same line or the line directly above (not just the check
   name), with a self-check (good and bad fixtures). The existing ones meet
   it.
2. docs/style.md 1.1 says so: fix the code where it can satisfy the check;
   otherwise a NOLINT naming the check, with the reason beside it; the
   allowlist is backlog only. Where an allowlist line is really a
   deliberate exception (the seven `dcfs/testonly/*.cc` link-time fakes for
   `misc-use-internal-linkage`), it becomes a NOLINT with its reason and
   the line is deleted.

Implementer for 1, mechanical for 2's conversions.

## 25.31 clang-tidy never sees header-only libraries (from 25.30) (merged 2026-10-17)

25.30's implementer found that `style_findings_here` (tools/style_checks.bzl)
analyses only the first header-only library in a package: they all share
`srcs = None`, so every later one is skipped, and clang-tidy has never
analysed those headers (`dcfs/ret_check.h` among them). Fix the macro so
every header-only library's headers are analysed. The findings it then
surfaces cannot go on the allowlist (25.30): each is fixed, or becomes a
NOLINT naming its check with its reason. Show the count of new findings
before fixing. Implementer, mechanical for a large batch of fixes.


## 25.32b Style review fixes for 25.32 (from the post-merge review, 2026-10-17; merged 2026-10-17, 212786d, Gemini Flash)

The post-merge style review of 8158196 found no correctness bug. To fix:
`make_index.py` gets `main(argv)` with argparse and `encoding="utf-8"`;
the plan step goes in each module docstring; `test_index.py` becomes
`index_test.py` (and 25.29's `test_headings.py` becomes `headings_test.py`);
`tempfile.TemporaryDirectory` with cleanup replaces `mkdtemp`; both pin
READMEs say how the sha256 was obtained; tip 122 is described as an uncited
spot check; comment the title split and the exact `published: true` match;
`html.unescape` titles and write `_posts/<file>` in the index; one blank
line in `tools/BUILD.bazel`. The citation regex becomes the reviewer's
whole-file, `\s+`-tolerant form (no bare `tips/`, no `TotW 25.32` false
hit), with tests for a wrapped citation, a version number and two
citations on a line. docs/style.md section 5 gains the reviewer's
decisions: `TemporaryDirectory` with cleanup, `encoding="utf-8"` in every
`open()`, `<name>_test.py`, prose scans read whole files, and one
`TotW #N` per cited tip.
## 25.33 A Status is never dropped from a message (russ, 2026-10-17)

russ, on style question 3 (bench diagnostics): "*ALWAYS* include the Status
if you have one in the message. Dropping a Status without logging or
returning it silently suppresses the root cause of errors! Also an aside:
Status implements AbslStringify. So it should be `StrCat("open ", path,
": ", status)`."

- **The rule, in `docs/style.md` 1.6/1.7:** a failed `Status` that is not
  returned is logged or put into the message that replaces it, whole:
  `StrCat(what, ": ", status)` or `LOG(...) << status`, never
  `status.message()`, which drops the code and the errno payload. Bench
  diagnostics (`SkipWithError`), fsck findings, test helpers and tools
  included.
- **The sweep:** every `.message()` of a `Status` in `dcfs/`, `bench/` and
  `tools/` (19 in production files on 2026-10-17: `bench/dcfs_bench.cc`,
  `dcfs/backing.cc`, `dcfs/fsck.cc`, `dcfs/testonly/invariant_checker.cc`)
  and in tests. Where a user-facing line changes (fsck's usage and
  findings now print the code), update its tests and README text, and list
  every changed line in the report for russ.
- **Mechanical check:** `tools/repo_shape.py` (or a clang-query matcher in
  `tools/style_matchers/`, whichever is exact) refuses `.message()` on an
  `absl::Status`/`StatusOr` in those directories, with no allowlist unless
  russ approves an entry. With its unit test.
- **Dropped statuses:** investigate a matcher for a `Status` whose failure
  branch neither returns, logs nor stringifies it (e.g. `if (!s.ok())
  return false;`, `SkipWithError("failed")`). Build it if it is exact
  enough to run with no allowlist; otherwise list what it finds, fix those
  sites, and report the design.

Owner: dcfs-implementer; a style review before merge.

As built (2026-10-17, step-25.33): `status_message` (enforced, no allowlist) and
`status_dropped` (report only, 21 findings: 3 in production, all answers or
carried statuses; 8 in bench; 10 in tests) in `tools/style_matchers/`. Every
`.message()` of a Status is gone from `dcfs/`, `bench/` and `tools/`. Bench
`Start`/`WaitMounted`/`IsMounted`/`RssBytes`/`DropCaches` still return bool or a
sentinel and are the remaining `status_dropped` bench findings.
`StrCat(status)` includes the "=== Source Location Trace: ===" lines
(AbslStringify uses kWithEverything); the invariant checker's one-line console
text uses `ToString()` for that reason.

## 25.34 Guest tests in C++: the helpers, the rule, a first port (russ, 2026-10-17)

russ, asked whether we should write shell at all: "I suspect no, since we
have very little tooling (e.g. no clang-tidy) and less developed style
guides around it"; on shell being natural for "mount, run this as uid
1000, crash, remount, compare": "perhaps, but we can do it in C++ with only
a few helper functions just fine. ... and harder-to-measure things like
style are better developed in C++". About 21,700 lines of guest shell
(`test/qemu/guest/`) exist today; `qemu_cc_test` already runs C++ tests in
the guest.

- **The helpers** (`testonly`, beside `dcfs/testonly/`): the few
  functions a guest scenario needs, each returning `Status`/`StatusOr`
  per style 1.6: mount and unmount dcfs (options as the mount helper takes
  them), run a function as a uid/gid/groups (fork, `setresuid`, wait,
  carry its result back), crash the daemon (SIGKILL) and a power cut
  where the harness supports one, remount, list and compare a tree
  (names as bytes, attributes, the backing against the mount), and the
  shared assertions the shell `lib.sh` gives today (a check's name, the
  wanted and actual values, the backing's answer). Derive the set from
  what `lib.sh`, `fault_lib.sh` and two or three scripts actually use;
  nothing speculative.
- **A first port:** one medium guest script (not `credentials.sh`, which
  17.2e is changing, nor ones 26.36 is editing), ported to a
  `qemu_cc_test` with the same checks and the same names, shown equivalent
  (the C++ test fails where the script fails: break the behaviour once
  and show both fail), the script deleted. Report lines before and after.
- **The rule:** `docs/style.md` section 4 and `AGENTS.md`: no new shell.
  New guest tests are C++ (`qemu_cc_test` with the helpers); shell is
  allowed only as thin glue (the guest `init`, Bazel wrappers, a few
  lines that `exec` a binary). A mechanical check (`tools/repo_shape.py`)
  refuses a new `*.sh` under `test/qemu/guest/` and `test/qemu/` outside
  a list of the existing files, which only shrinks.
- **The rest of the port** is listed, not done: each remaining script with
  its size and what it needs from the helpers, in order of value (most
  edited, most fragile first), as numbered follow-ups. Existing scripts
  port when a step would otherwise change them substantially.

Owner: dcfs-implementer; an Opus review of the helper API before the
port is merged, since every future guest test is written against it.

## 25.32 A pinned copy of Abseil's Tips of the Week (russ, 2026-10-17: "OK") (merged 2026-10-17, 8158196)

The Tips of the Week are adopted as design guidance (`docs/style.md`,
russ 2026-10-09) and cited by number in reviews, from memory today, and
not at all by a reviewer without network. Like 25.29's style guides:

- **Pin** `github.com/abseil/abseil.github.io` (Apache-2.0; the tips are
  Markdown in `_posts/`, 86 published, TotW 1 to 234 with gaps) as an
  `http_archive` with a sha256, in `third_party/abseil_tips/` with a
  README (why, the pin, how to update, licence) and an entry in
  `docs/licenses.md`. No render step is needed (already Markdown).
- **An index:** a build output mapping tip number to title and file
  (the files are named by date), so "read tip 122" is one lookup.
- **A test** in the style of 25.29's `headings_test`: the archive still
  has every tip we cite.
- **A citation check:** every TotW number cited in `docs/style.md`,
  `docs/abseil-utilities.md`, `docs/design.md` and C++ comments (forms
  like "TotW 103", "tips/103", "Tip of the Week #103") is a published
  tip, so a number cited from memory that does not exist fails. With its
  unit test.

Host-only. Owner: dcfs-implementer; a style review before merge.

As built (2026-10-17): `@abseil_tips` pins abseil/abseil.github.io at
`e9e24835cb88` (sha256 in `third_party/abseil_tips/README.md`);
`//third_party/abseil_tips:tips` builds `index.tsv` and `tips.md` (every tip
under `# TotW #N: title`, in place of one file per tip); `index_test`,
`make_index_test` and `//tools:totw_citations_test` (unit tests over fixture
trees plus the real tree) are the checks. The archive has 85 published
`totw` posts for 83 tips (TotW 3 and 5 are published twice; the later file is
taken) and TotW 132 unpublished, not 86. The tree cites TotW 42 and 103 only;
both are published, so the check finds nothing today.

## 25.33b Three kinds of message, and waitexit tested exactly (done)

Merged `486772f`, `88b30933`; the exact waitexit test is delivered too
(inventory, 2026-10-24). No remainder under this step; the boot.sh port
is separate 25.34 follow-up work.

russ: "there's three types of messages: 1. I succeeded in doing the thing 2.
I failed in doing the thing 3. The infrastructure underneath me failed ...
It's really 3 where the full debugging payload for a Status comes into
play"; and "ok" to the mechanism:
- Kind (2) outcomes stop being Statuses where practical: fsck's findings
  become plain results (the FsckReport's words), benchmark skips say what
  could not be measured.
- Where a lower layer's Status is itself the domain answer, the caller
  turns it into finding text through one named helper, `FindingText(const
  absl::Status&)` (its message), which the `status_message` matcher
  exempts; nothing else may call `.message()`.
- Kind (3) keeps the whole Status, full payload, in logs and in report
  lines alike.
- Classify every line 25.33 changed (fsck, bench, the invariant checker)
  and the provisional `ToString()` uses its fix round added; docs/style.md
  1.6 states the three kinds with russ's words.

Also (from 26.36's review, russ: "why do we need to let a broken waitexit
slip past?"): a unit test of `testutil`'s `waitexit` with `-Wl,--wrap`
fakes of `pidfd_open` and `poll`: a first "not ready" must make it poll
again, a readable pidfd must make it return 0; failing first against a
`waitexit` that returns at once. boot.sh's guest check stays as an
end-to-end smoke test.

Owner: Gemini (agy) for the sweep and the test, a style review after.

**boot.sh ports to C++ next** (russ, 2026-10-17: "I think this is the
kind of 'large changes' that trigger the rule of rewriting shell scripts
in C++. Maybe it's time to rewrite boot.sh."): after 25.34 merges, the
first follow-up of its port list is `test/qemu/guest/boot.sh` as a
`qemu_cc_test` on 25.34's helpers, same checks and names, shown
equivalent by one deliberate breakage, the script deleted. Its `waitexit`
and `waitpath` checks stay end-to-end smoke tests; the "does not return
early" claim lives in the exact unit test above.

As built (2026-10-17, step-25.33b): `FindingText(const absl::Status&)` in `dcfs/fsck.cc`
is the single exempt helper in `tools/style_matchers/status_message.query`; domain outcomes
stop carrying Status where practical (benchmark skips say what could not be measured);
Kind 3 infrastructure failures retain the whole status; `waitexit` unit test
(`//test/qemu:waitexit_test`) with link-time `--wrap` fakes of `pidfd_open` and `poll`.

### Merge record (clerk batch 17, 2026-10-18)

- **25.34 merged 2026-10-18** by fast-forwarding main to 45b64446, so the
  shfmt hashes in `.git-blame-ignore-revs` (34fa44b9, 67f7230f) stay valid.
  Two style-review rounds (`docs/plan/review-findings.tsv`, rounds 1 and 2);
  their outcomes are fixed/merged, and the Q rows are decided. The merge
  includes status_wire (SerializeStatus and ParseStatus, testonly, protobuf
  36.2), `testonly::RunCommand`, `execv(span)`, `poll(Duration)`, and
  DcfsMount with an optional pid_t (pidfds deferred to 25.42).
  kernel_facts_test is a manual weekly `qemu_cc_test` with its own image; it
  fixes CI run 39138000104's bench_smoke SQLITE_FULL.
- Evidence: fast 98 pass; presubmit removed_test (three targets), testonly,
  syscalls tests and kernel_facts (three) pass; bench_smoke_test_{xfs,btrfs}
  pass under coverage. Lane 5's xattr differential test is unblocked.

### Follow-ups from the 25.34 fix round and 17.6 (clerk batch 12, 2026-10-18)

- **A mount start races an immediate unmount.** `DcfsMount::Start` returned
  as soon as the mount was visible; an unmount straight after it made the
  daemon die with "The FUSE mount of /mnt/twice is not in
  /proc/self/mountinfo" (exit 32), because the mount is visible before the
  daemon's own mountinfo check runs. Decide whether dcfs tolerates an
  unmount that races its start (behave like the backing: a native mount can
  be unmounted at once). 25.34 works around it by statting the mountpoint in
  `Start`. Owner: dcfs-protocol (mount namespaces). Open for russ's decision.
- **Note from 17.6:** `test/qemu/guest/kernel_facts.sh` becomes a
  `qemu_cc_test` once these helpers land.
- **InChild's early-return reap is untested.** `InChild`
  (`test/qemu/guest/guest.cc`) reaps the child through an early-return
  Cleanup when reading its socket fails, and no test covers that path. The
  implementer said there was no practical way to test it. russ (2026-10-18,
  "Our syscalls wrapper will allow this. No?"): it can be tested. Before
  25.41: a guest_test variant with a `-Wl,--wrap` fake of `read` that fails,
  asserting the child is reaped (no zombie: `waitid` reports it gone). After
  25.41: `InChild` takes `Context`, and the test injects a failing
  read. Queued, not started. Owner: dcfs-implementer. Cross-referenced from 25.41's migration list (step 9).

## 25.35 Strong types for IDs and sentinels (russ, 2026-10-17; queued, M2)

Dependencies: after the dependency-injection step, to be written.

Add `dcfs/strong.h` with `StrongInt<Tag, Rep>` (explicit construction,
`.value()`, comparisons, `AbslHashValue`, `AbslStringify`, arithmetic only
where the tag opts in, an optional per-tag validity check run by a
`StatusOr` factory and a `consteval` constructor) and `StrongString<Tag>`
(owning `std::string`, same hooks, optional validity check). Each lands
with its first users: `InodeId` (today `using InodeId = int64_t`,
`metadata_cache.h:57`), FUSE nodeids (reject 0), backing inode numbers,
generations, `fuse_gen`, `Populated::stub`'s id-0 sentinel,
`LookupResult::id = 0`, pids, and file descriptors' -1.
Note: `InterruptionPoint` (22.5) is a dedicated literal-only class and is
not built on these.

## 25.36 Codebase-wide strong-type scrub (russ, 2026-10-17; queued, M2)

Dependencies: after 25.35 and the dependency-injection step, to be written.

Convert the remaining typedef'd ints and sentinel-carrying values to
strong types, starting with `syscalls::` signatures that take `uid_t`,
`gid_t`, `mode_t`, `dev_t`, `ino_t`, `pid_t`, `off_t`, and raw fds. One
module at a time; behaviour-neutral; the tests prove it.

## 25.37 `syscalls::` buffers as spans (russ, 2026-10-17; queued, M2)

Dependencies: after 25.36 and the dependency-injection step, to be written.

Every `syscalls::` wrapper taking a pointer and a length (`write`,
`pwrite`, `read`, `pread`, `getdents64`, `getxattr`, `setxattr`,
`listxattr`, `readlinkat`, ...) takes `std::span`. The codebase's
convention is `std::span` (102 uses, no `absl::Span`), and
`docs/style.md` already writes it. `docs/abseil-utilities.md`'s swaps
table says the same for `(const T *p, size_t n)`, with that reason.

## 25.38 `syscalls::` closer to libc, but typed (russ, 2026-10-17; queued, M2)

Dependencies: after 25.37 and the dependency-injection step, to be written.

Clerk batch 59 (2026-10-21): 25.80 pulls items 2 and 7 forward for
`dcfs/backing.cc`.

Russ's decisions:

1. Flag bitmasks are typed: `OpenFlags`, `AtFlags`, `RenameFlags` and
   `Mode`, so swapped flags, or a mode passed where flags belong, do not
   compile.
2. `DirFd` is distinct from `FileDescriptor` for the `*at` calls.
   `AT_FDCWD` is unrepresentable as a `DirFd`.
3. `PathComponent` is a strong string of bytes: non-empty, no `/`, not `.`
   or `..` unless the call asks for them, escaped when printed. The name
   comes from POSIX's "pathname component". Russ is on the fence; the
   orchestrator chose it.
4. Data buffers are `std::span<std::byte>`. Names and link targets stay
   byte strings.
5. `WriteAll` and `PreadFull`-style helpers for short transfers are not in
   `syscalls.h`, which mirrors libc calls only. They go in a separate file,
   e.g. `dcfs/file_io.h`.
6. Times are `absl::Time` and `absl::Duration`, provisional on a precision
   check first. Verify that `statx_timestamp` and `timespec` (int64 seconds
   plus nanoseconds, `UTIME_NOW` and `UTIME_OMIT`) round-trip through
   `absl::Time` and `absl::Duration` without loss across the full range,
   testing the extremes. Only then does the codebase convert, not urgently
   (russ clarified). A converted time or duration becomes `absl::Time` or
   `absl::Duration` as early as possible after it enters the program: where
   it is pulled out of an incoming struct.
7. Calls that return a new descriptor return the owning `FileDescriptor`.
8. Nullability on every remaining pointer, enforced by a clang-tidy check.

Compile time first (russ): fcntl's operation becomes a template argument,
with a runtime overload only where the value must come from a variable.
Likewise the other operation-selector arguments (ioctl request codes, prctl
options).

Every rule in this step gets a mechanical check: a clang-tidy or
clang-query matcher, or a type that makes the wrong code not compile.

## 25.39 Mechanize every style rule (russ, 2026-10-17; done in part, M2; raised in priority 2026-10-18)

Status, checked 2026-12-28: 25.39a, diff coverage, done 2026-10-23 (2f939c38d)
to 2026-10-28 (6d0188651). 25.39b, 25.39c and 25.39d are queued.

Dependencies: after 25.38.

Priority (test-placement analysis 2026-10-18): about 60 % of should and
blocker review findings are style, docs, comment or citation findings that
only readers catch today, so this is the bigger lever on review cost. It
goes first in the M2 queue.

Russ: "remember to add mechanical enforcement for all the style rules we
can!"

Steps:

1. Inventory every rule in `docs/style.md` into a table with the columns
   rule, mechanism today, and why not mechanical. The mechanism is one of:
   clang-tidy, a clang-query matcher in `tools/style_matchers`,
   `banned_symbols`, a type that makes the wrong code not compile, or
   review only.
2. Add a check for each rule that can have one, with good and bad examples
   like the existing matchers. Each new check fails first on a bad example.
3. First candidates:
   - Time values. Ban raw time types (`time_t`, `struct timespec`,
     `struct timeval`, `struct statx_timestamp`) and integer variables or
     fields named `*time`, `*_sec`, `*_ns`, `*_ms` or `*_us`, outside the
     `syscalls::` boundary and the conversion helpers. Code must write
     `absl::Time t = FromStatx(st.stx_mtime)` or similar.
   - Nullability on raw pointers (clang-tidy).
   - No in-band sentinels where detectable: comparisons of IDs, pids or
     fds against 0 or -1 outside the boundary.
   - `std::optional<std::string_view>`, or an optional of a type with an
     empty state: the absence-versus-emptiness rule.
   - Immediately invoked capturing lambdas returning `Status` (1.6a).
   - TLA+ comment length (1.9 applied to `formal/`).
   - Kernel citations naming a version and no host paths: grep for
     `~/Sources` in code comments.
   - Kernel-citation checker (test-placement analysis 2026-10-18): every
     `path:line (Linux vX)` in code and docs is checked against that tag in
     the pinned kernel source. Wrong line numbers were review findings in
     22.5, 17.6 and 25.28b.
   - No production caller (russ, 2026-10-18, asking whether a dead-code check
     would have flagged `syscalls::kill` and `syscalls::waitpid`). Today
     `-Weverything` catches only unused statics, locals, parameters and
     private fields; the coverage gate counts a function as covered when only
     its own test calls it; mutation testing is weekly. The check links every
     shipped binary (`dcfs`, `mount.dcfs`, the umount helper, `fsck.dcfs`, and
     the shipped tools) with `-ffunction-sections -Wl,--gc-sections
     -Wl,--print-gc-sections` for our code, collects the functions of ours
     that the linker discards (no shipped caller), and fails on any not in an
     allowlist with a reason. A test-only caller does not count, and
     `testonly` targets are excluded. The allowlist only shrinks: a new entry
     fails the test. It is a Bazel test, so it runs before review. Scope
     (russ, 2026-10-18: "the linker wouldn't catch it, since it's still
     called from production code. The kernel just never sends the
     message"): this check catches only functions with no production caller,
     the leftovers after a deletion. It does not catch a handler the kernel
     never invokes; that is 12.27's branch-reachability check on the model
     with FUSE passthrough (items 11 and 12 there).
     Guidance (orchestrator, 2026-10-19): where a startup refusal makes a
     runtime-conditional path impossible, make the path unrepresentable by
     type (for example, a passthrough handle type), so the compiler rejects
     the dead branch instead of the check finding it.
4. Items for this step, not done by the clerk:
   - `tools/agents/foreman.py`'s review prompt (`run_review`) takes the
     findings block format from the reviewer agents
     (`.claude/agents/dcfs-reviewer.md`, `dcfs-style-reviewer.md`, the
     "End every report with a findings block" section). That is a code
     change: it lands here, not as a clerk edit.
   - `tools/agents/review_findings.py` and
     `docs/plan/review-findings.tsv` do not exist yet. The orchestrator
     appends findings through `review_findings.py`; the script is a step
     item here.
5. Diff coverage in CI. Every line and branch that a change adds or
   touches is covered by a test, or is listed in `docs/coverage.md` with
   its reason (AGENTS.md: "new code arrives fully covered"). Today's gate
   checks only that the total does not drop below the baseline, so a new
   uncovered branch passes while the total stays above it. This catches
   code that never runs: 25.34's untested `RET_CHECK` in `syscalls::system`
   and 22.5's interrupted-getattr branch. It is a Bazel target with declared
   inputs (AGENTS.md: "Everything goes through Bazel"), so its results cache
   soundly and CI runs it like any test; no script outside the graph.
6. Mutation runs on changed code as a routine merge gate, with
   `tools/mutation/mutate.py` run through Bazel as in item 5. A surviving
   mutant blocks the merge (style 1.10a). This catches code that runs but
   that no test checks: 25.34's `setgroups` never asserted, both-sides-fail
   comparisons, and `InodeOf`'s dropped status. Evidence:
   `docs/plan/review-findings.tsv`, where test-gap is the largest
   substantive category (8 of 54 on 2026-10-17).

**Split into reviewed slices (backlog order, russ, 2026-10-19: "Yes I approve
proposal 2 as a whole."; `process.md` `rule-reviewed-slices`).**
- **25.39a** diff coverage on changed code (item 5). No prerequisite.
- **25.39b** the mutation gate on changed code (item 6). Prerequisite: the
  Bazel pattern of 25.39a. Q, open; carries the reusable Bazel changed-code
  mutation target and result format. 25.107 carries its pre-merge
  invocation, widened changed-function scope, survivor disposition and
  merge-record evidence. One gate with two slices, not two survivor
  campaigns; CI remains advisory as russ ruled.
- **25.39c** the style-rule inventory and the first checks, one rule per
  commit. Prerequisite: 25.38 (the DI interfaces exist).
- **25.39d** the "no production caller" check. Prerequisite: 25.38.
  Kernel citations live in 25.45 item 1.

## 25.40 Support FUSE_STATX (russ, 2026-10-17; queued, M2)

Dependencies: none among the style steps; the M2 row lists it after
25.39.

The kernel (FUSE protocol 7.39, Linux 6.6; cite `include/uapi/linux/fuse.h`
and `fs/fuse` by version and path when written) can pass the caller's
statx mask to the daemon. dcfs requests from the backing by the rule
"fetch the minimum needed, measured in backing operations and their
cost": request what the reply needs, do not trim fields that come free,
and request costly fields (e.g. STATX_DIOALIGN) only when asked. dcfs
caches everything statx returned (`stx_mask` says which fields are valid).

Steps:
1. Check libfuse support first (the lowlevel op and the capability). If it
   is missing, say what it takes; a libfuse patch joins the planned
   patches list, in `docs/plan/notes/kernel-patches.md` or its libfuse
   counterpart `docs/plan/notes/libfuse-passthrough.md`.
2. Where the kernel sends FUSE_STATX, dcfs requests the fields the reply
   needs, and caches every field the reply returns. Where the kernel does
   not send FUSE_STATX, dcfs falls back to GETATTR.
3. Tests run with and without FUSE_STATX, so both paths are covered.
4. Compatibility (russ, 2026-10-17): support runs at least back to Linux
   7.0, his Ubuntu 24.04 LTS HWE kernel. State the tested kernel floor in
   `README.md`.

## 25.41 Replace link-time `-Wl,--wrap` fakes with dependency injection

Status: approved 2026-10-19 (drafted 2026-10-18 by Gemini 4 Argon, high);
rewritten 2026-10-19 (clerk batch 47) around one `Syscalls` interface, after
russ's rulings below. It runs after 25.57 (the door moves up to `backing::`).
russ approved the step on 2026-10-19 ("Yes, and yes.", to the orchestrator's
question), on the strength of his 2026-10-18 rulings quoted below. It
unblocks 25.35, 25.36 and 25.38, which go to M2 module by module, one
library per commit and about 800 changed lines per review round
(`process.md` `rule-reviewed-slices`). The chain rewrites call sites that
protocol steps also edit in `dir_cache_fs.cc`; pause it during 22.7 if the
conflicts bite.

The draft's inventories of the `-Wl,--wrap` uses (Appendix A) and of the
`syscalls::` layer (Appendix B) are in
`notes/dependency-injection-2026-10-18.md`; Appendix B describes the
layering before 25.57 and is history after it.

**Rulings (russ, 2026-10-19), which replace the draft's three interfaces.**
Asked "why did we need that again?": "For the BackingSyscalls interface we
had planned, why did we need that again? Why not just RealSyscalls and one or
more fake syscalls implementations for tests?" The three-way split
(`BackingSyscalls`, `LocalSyscalls`, `ProcessSyscalls`) only mirrored the
door-guarded library, which 25.57 dissolves, so it is dropped. The design is:

- One pure virtual `Syscalls` interface, with one member per syscall named
  for its libc and manpage name in lower case (`read`, `openat`, ...; russ,
  2026-10-19: "Let's make the Syscalls interface use the man page naming
  convention."). This is the one naming exception; every other function
  stays CamelCase, including the door-guarded `backing::Read` and
  `backing::Openat` above the seam.
- `RealSyscalls`, the one production implementation, whose members are the
  thin layer: each makes the libc call itself (`RealSyscalls::read` calls
  `::read`; `RealSyscalls::openat` calls `::openat` and wraps the result at
  once in a `FileDescriptor` bound to `*this`). There are no separate
  `syscalls::` free functions and no `RawFd` type.
- Test fakes derive from a `DelegatingSyscalls` base in `testonly/` that holds
  the inner `Syscalls` by reference and forwards every member (single
  inheritance; no virtual inheritance; never derived from `RealSyscalls`).
  One or more fakes override what a test needs.
- `Context` carries a `Syscalls &` (constructed in `main` and in the test
  harnesses; no global `Default()` accessor). Typed signatures, `Status`
  and nothing else is the rule for every member. `RealSyscalls`'s members
  are tested directly against the real kernel in the guest; tests elsewhere
  fake `Syscalls`. The `Syscalls` interface is the only seam.
- Naming mechanics (russ, 2026-10-19, above). `.clang-tidy` enables
  `readability-identifier-naming` (through `readability-*`) with no
  `CheckOptions` for it, so its defaults apply; the step makes it accept
  lower_case methods on `Syscalls` and its implementations only. The step
  decides how: a per-class naming configuration if clang-tidy supports
  one, a `NOLINT` region around the interface with the reason, or a small
  clang-query check that lower-case methods occur only in `Syscalls`
  implementations. `docs/style.md` `rule-function-names` then says which.
  The mechanics for the CamelCase rule on the rest of the code are 25.58
  (the orchestrator's proposal, clerk batch 49), which runs first and
  enforces it under 25.39. The per-op `ioctl` and `fcntl` members take the
  request's name in lower case behind the typed `ioctl<OP>`/`fcntl<OP>` front ends; the step may
  settle the exact form.
  The layering (russ, 2026-10-19; see the superseded note below):

  ```
  backing::ReadFile(ctx, ...)
    -> backing::Read(ctx, ...)         door check, then:
    -> ctx.syscalls().read(...)        the seam: RealSyscalls or a test fake
    -> RealSyscalls::read(...)         the thin layer: one libc call
    -> ::read
  ```

- One way to reach the kernel, by library. Only `RealSyscalls`'s library may
  include libc syscall headers or call libc syscall functions;
  `banned_symbols` and `rule-no-raw-syscalls` are narrowed to that library,
  with no exceptions (russ, 2026-10-19: "I don't like having
  FileDescriptor::close having an exemption (nor any other exceptions)").
  A genquery golden test pins that the library is visible only to the
  binaries' `main` and the testonly harnesses that construct a
  `RealSyscalls`, like `dcfs/syscalls_backing_users.txt` today. Daemon and
  backing code reach the kernel only through the `Syscalls &` they are
  given. This rule and the golden are part of this step (sub-steps 1 and 8).
  How each former exception goes:
  1. Ownership is RAII at creation (russ, 2026-10-19: "No, RAII-at-create
     avoids leaks. I want other options.", then "Ok to Option 1."). Every
     member that obtains a kernel resource (`openat`, `pidfd_open`,
     `socketpair`, `eventfd`, `signalfd`, ...) returns an owning type
     bound to the `Syscalls` that made it: `RealSyscalls::openat` calls
     `::openat` and wraps the result at once in a `FileDescriptor` bound
     to `*this`, whose destructor calls `syscalls_->close(...)`. The
     constructor is reachable only by `Syscalls` implementations, through
     a passkey type, so nothing else can make an owning descriptor that
     closes behind the seam. Fakes construct `FileDescriptor`s bound to
     themselves and see every close, so they can count opens and closes
     (fd-leak tests). `FileDescriptor` grows from 4 to 16 bytes, which is
     negligible. `RealSyscalls::close` is the one place that calls
     `::close`.
  2. The daemon's lock file uses `ctx.syscalls()` like everything else; its
     old exemption existed only to skip the door, which now lives in
     `backing::`.
  3. Each binary's `main` (`fsck.dcfs`, `mount.dcfs`, `tools/process_runner`,
     `test_first`, `bench`, the daemon) constructs one `RealSyscalls` first
     and passes `Syscalls &` down; no globals, no default instance. This
     covers the host tools.
  4. The subprocess child after `fork` (`dup2`, `execv`, `_exit`) calls
     through the same `Syscalls &` (a virtual call does not allocate).
- Restrictions the three libraries carried (only startup forks, only
  `bench/` and the tools reach `execv`) are call-site checks if they are kept
  at all (`tools/banned_symbols.txt`, a `repo_shape` rule), not interface
  boundaries. Which to keep is decided when the step starts.

**Superseded again (russ, 2026-10-19; the [log entry](/docs/plan/log.md),
"the thin layer is `RealSyscalls`").** The thin `syscalls::` free functions
and the `syscalls::RawFd` type recorded earlier the same day are gone. russ
rejected the `RawFd` design ("No, RAII-at-create avoids leaks. I want other
options.") and chose the option that folds the thin layer into `RealSyscalls`:
"Ok to Option 1." Read "the thin `syscalls::` wrappers" below as "the
members of `RealSyscalls`".

**Superseded (russ, 2026-10-19; the [log entry](/docs/plan/log.md), "thin
`syscalls::` wrappers").**
russ asked: "I'm waffling on the decision to pass the Syscalls interface into
the syscalls:: functions vs having the syscalls:: functions be true thin
wrappers around the libc functions. What do you recommend?", then on the
recommendation: "I like your recommendation. Make it so". This reverses his
2026-10-18 ruling that the `syscalls::` free functions take `Context`
(`syscalls::write(ctx, ...)`; "Actually, let's have the syscalls:: free
functions take Context. It can pull Syscalls from inside it ..."). Why: the
same principle as the door decision (thin wrappers must not grow features;
injection dispatch is a feature); one seam at one place; no `Context`
threaded through code nobody fakes (this step's draft already exempted
`close` for that reason); "who calls the kernel" is greppable and
enforceable. The rest of russ's 2026-10-18 rulings stand: the typed
signatures stay ("Be sure not to let that invalidate the other libc
deviations we've already done (such as changing pointer+len to std::span, or
changing char* to string_view)."), and the `Syscalls` members are public,
reached only by BUILD visibility and a genquery test, not the compiler
(`docs/style.md`, rule-function-names; russ, 2026-10-18: "maybe we keep the
Syscalls functions public, but control access via BUILD visibility?", then
"Yes"). Now the members' only callers are `backing::` (and other code
holding a `Syscalls &`) and the testonly fakes, and the only code that calls
libc is `RealSyscalls` (no exceptions, above).
libfuse gets its own small seam (`FuseLowlevelOps`), separate from
`Syscalls`.

**Relation to prior decision (`docs/design.md:3292-3312`).** On 2026-10-16
`docs/design.md` recorded keeping `-Wl,--wrap` after reverting
`attic/virtual-syscalls` because that branch (1) collapsed the syscall
libraries into one, weakening `//tools:syscalls_backing_users_test`; (2) left
two ways to call a syscall (`RealSyscalls::Default()` and free functions);
and (3) used virtual-inheritance mixins. This step answers (2) and (3)
directly: one way to call (`ctx.syscalls()`; libc is called only by
`RealSyscalls`, with no exceptions) and single inheritance. For (1), 25.57
has already moved the door's enforcement to the `backing::` layer and the
check that the backing layers do not call a `Syscalls` member that has a
`backing::` twin, so one interface no longer weakens the invariant.

**Why.** Link-time wrapping relies on glibc symbol names (`openat64`,
`fstatfs64`), fragile IA-64 C++ mangled names, inlining avoidance across
translation units, global mutable state in tests
(`dcfs/dir_cache_fs_test.cc`), and reserved-identifier exceptions
(`.clang-tidy`, `tools/raw_syscalls_test.py`). Template-parameter injection
and a per-thread fault table inside `syscalls::` were rejected (the first
moves `.cc` files into headers and breaks the `.o`-level symbol bans; the
second is a test-only knob in production code, `docs/style.md` 2).

**Seams.**
- **Nth-call faults:** a `CountdownFault` helper in `testonly/` decrements a
  counter on matching calls and returns `ErrnoToStatus(err, op)` when
  `++calls == fail_at` or while `times-- > 0` (for the existing wrap tests).
- **Typed ioctl and fcntl:** member templates cannot be virtual, so the
  `Syscalls` interface has per-op virtual members named for the request in
  lower case (for example `ioctl_fs_ioc_getfsuuid`, `fcntl_getfl`; the step
  settles the exact form), each of which `RealSyscalls` implements with one
  `::ioctl` or `::fcntl` call. The typed `ioctl<OP>(...)` and
  `fcntl<OP>(...)` front ends (russ, 2026-10-18: "Yes, ioctl and fcntl
  become free function templates.") are non-virtual templates, on
  `Syscalls` or free templates taking a `Syscalls &`, that pick the member
  for `OP`, as in 25.38. The step settles which of the two reads simplest
  and uses it everywhere.
- **Libfuse seam:** a `FuseLowlevelOps` interface on `FuseSession` and
  `FuseRequest` for `fuse_passthrough_open`, `fuse_passthrough_close` and
  `fuse_reply_none`, replacing three wraps.
- **Trace-validation and recovery fault tests:** the six negative tests in
  `DIR_CACHE_FS_FAULTS` test `//formal:trace_validate` by corrupting `dcfs`
  at link time. Four (`syscall_before_phase1`, `snapshot_after_syncfs`,
  `create_syscall_before_phase1`, `swallow_syscall_error`) become `Syscalls`
  fakes that emit or alter trace events; `skip_mark_unknown` and
  `phase3_before_syscall` become a `sqlite3_authorizer` on the test's
  `sqlite::Database` or direct negative tests on `trace_validate`. In
  `dir_cache_fs_crash_during_recovery_test`, a `Syscalls` fake fails `statx` /
  `open_by_handle_at` on the first recovery pass and on the root-nlink
  probe.
- **`tools/waitexit.c`:** russ (2026-10-18) asked why it needs a seam: first
  check whether it is still used once 25.34's guest tests are C++. If not,
  delete it; if it stays, it moves to C++ on `Syscalls`.

**Migration order (small mergeable commits, each tested).**
1. **Define `Syscalls`, `RealSyscalls` and `DelegatingSyscalls`;** make
   `Context` carry it, `backing::` call `ctx.syscalls()`, and confine
   libc syscall calls and headers to `RealSyscalls`'s library with no
   exceptions (`banned_symbols`, `rule-no-raw-syscalls`, the genquery
   golden); `FileDescriptor` is born in `Syscalls` (RAII at creation, passkey
   constructor, closes through its `Syscalls`); today's `syscalls::` call
   sites are renamed to `ctx.syscalls()` or a passed `Syscalls &`; every
   `main` builds a `RealSyscalls`. Measure `dcfs_bench` before
   and after (miss-heavy and mutation-heavy). The
   step stops for russ if the cost is not negligible. *Test:* unit tests of
   `RealSyscalls` and `DelegatingSyscalls` plus
   `//tools:syscalls_backing_users_test`.
2. **Migrate `//test/qemu:waitexit_test` and
   `//dcfs:startup_channel_fault_test`;** drop `--wrap=pidfd_open`, `--wrap=poll`, `--wrap=setsid`.
3. **Migrate `//dcfs:device_id_fault_test` and `//dcfs:backing_fault_test`;**
   drop `--wrap=ioctl`, `--wrap=fstatfs64`, `--wrap=getxattr`,
   `--wrap=listxattr`, `--wrap=readlinkat` and the
   `tools/style_checks_allow.txt` exception.
4. **Migrate `//dcfs:fsck_test`;** thread `Context` through
   `dcfs/fsck.cc`; drop `--wrap={fork,waitpid,dup2,flock,unlinkat}`.
5. **Migrate `//dcfs:fuse_request_test` and libfuse passthrough** to
   `FuseLowlevelOps`; drop the `fuse_*` wraps.
6. **Migrate `DIR_CACHE_FS_TEST_WRAPS`:** move `NoTransactionAt`,
   `DCFS_INJECT`, `WrappedCalls`, `FakeInodeNumbers`, hooks and
   `SetgroupsFault` into a `HarnessSyscalls` fake (a `Syscalls`) on the
   test harness's `Context`; delete the wrap list. *Test:*
   `bazel test //dcfs:dir_cache_fs_test
   //dcfs:dir_cache_fs_poisoned_test //dcfs:dir_cache_fs_slope_test
   //dcfs:dir_cache_fs_fault_sites_test`.
7. **Migrate `DIR_CACHE_FS_FAULTS` and
   `dir_cache_fs_crash_during_recovery_test`;** replace the eight
   `dcfs/testonly/` `--wrap` libraries with fakes or the authorizer.
8. **Delete the `--wrap` allow-lists, ban `-Wl,--wrap`, update docs.** Shrink
   any remaining direct libc or `syscalls::` caller and pin the empty
   exception set with the genquery golden (russ 2026-10-18 and 2026-10-19);
   remove `__wrap_` and `__real_` exceptions from `.clang-tidy` and
   `tools/raw_syscalls_test.py`; add a `style_checks_test` check banning
   `--wrap` in `BUILD.bazel` and `*.bzl`; update `AGENTS.md`,
   `docs/style.md` and `docs/design.md:3292-3312`. *Test:*
   `bazel test --config=presubmit //...`.
9. **Migrate the `InChild` reap test (25.34 follow-up).** `InChild` takes
   `Context` and the test injects a failing `read`; the early-return Cleanup
   reaps the child, and the test asserts no zombie (`waitid` reports it
   gone). *Test:* `bazel test //test/qemu:guest_test`.

**Risks.**
- *Bypassing the injected interface:* a caller invoking a member directly
  would skip `NoTransactionAt` and `FaultSitesTest`. Mitigation: the
  library confinement and the genquery test in sub-step 8, with no
  exceptions (`FileDescriptor` closes through the `Syscalls` that made it).
- *Variadic `openat`/`ioctl`/`fcntl`:* virtual members cannot be variadic or
  templates. Mitigation: split `openat` with and without a mode, and the
  `ioctl<OP>`/`fcntl<OP>` front ends over per-op virtual members (25.38).
- *Coverage baseline:* every `RealSyscalls` member and error branch stays
  covered, so total coverage never drops.

**Orchestrator review notes (2026-10-18).** (a) The hot-path claim is
unmeasured: sub-step 1 measures it. (b) The step executes the design
`docs/design.md:3307-3312` sketched when `--wrap` was kept. (c) Order: after
25.57, before 25.35 to 25.38, so strong types and spans land once on the final
interface. (d) Owner: dcfs-protocol for sub-steps 6 and 7 (the negative tests
touch the protocol); dcfs-implementer otherwise.

**Split into reviewed slices (backlog order, from backlog proposal 2,
2026-10-18, approved by russ 2026-10-19 as a whole: "Yes I approve proposal 2
as a whole."; `process.md` `rule-reviewed-slices`).** By module, now that
there is one interface: 25.41a the interface, `RealSyscalls`, the delegating
base and `Context` (sub-step 1), 25.41b the startup and process tests
(sub-steps 2 and 4), 25.41c the backing and device-id tests (sub-step 3),
then the fault tests per the six-test list in this section.

**docs/style.md to update when this lands** (beyond the 25.57 list)

- `rule-function-names`: the "Not yet true of the code" note, once 25.41 has
  landed.
- `rule-no-raw-syscalls` (about line 599): "Syscalls go through
  `dcfs/syscalls.h`", "a missing wrapper is added to `syscalls.h`" and "A
  test calls the `syscalls::` wrappers" become the `Syscalls` interface and
  `ctx.syscalls()`; the allowed place is `RealSyscalls`'s library only.
- 1.5 (`syscalls.h`, about lines 534 to 575): the section describes one thin
  wrapper per syscall in free functions named for the manpage; it becomes the
  `Syscalls` interface and `RealSyscalls`. `rule-syscall-wrappers` and "A
  helper that composes wrappers ... never in `dcfs::syscalls`" follow.
- `docs/rules/index-code.md` (about line 41, the "No raw syscalls anywhere"
  bullet, "one thin wrapper per syscall, named for its manpage"): it
  describes style 1.5 as it is today, so it changes with 1.5 when this
  lands (clerk batch 49, 2026-10-19).
- The `syscalls::open(...)` namespace example (about line 446) and 1.6's
  examples (about lines 1014 to 1025 and 1101 to 1104) calling
  `syscalls::setfsgid` and the like.
- 1.8 (about lines 1260 to 1268): "may call the `syscalls::` wrappers
  directly from any file".

## 25.42 Pidfds over pids (russ, 2026-10-18; queued after the 2026-10-23 quota reset)

Russ's rule (2026-10-18): "Prefer pidfds over plain pids"
([`docs/style.md`] section 1.5). A child or daemon is held as an owned pidfd,
signalled with `pidfd_send_signal`, and waited on with `waitid(P_PIDFD)` or
`poll`. The sources and their limits are in section 1.5: `clone3` with
`CLONE_PIDFD` or `pidfd_open` for a child or daemon whose pid this process
learns from the kernel, and `open("/proc/<pid>")` only where a pid arrives
from outside. A `/proc/<pid>` fd can be signalled but not waited on
(`kernel/exit.c:1786` (Linux 7.3-rc7)).

Scope: `DcfsMount`, `RunCommand`, fsck's and the startup channel's children,
[`bench/process.cc`] and the tools hold owned pidfds. `pid_t` holders across
`dcfs/`, `tools/`, `bench/` and `test/qemu/` become pidfds; a `pid_t` stays
only for printing or for an API that takes nothing else. `DcfsMount` holds
its daemon as a pidfd here, not as the `std::optional<pid_t>` that 25.34
keeps. Wrappers the steps need (`clone3`, `pidfd_open`, `pidfd_send_signal`,
`waitid`) are added to the syscall libraries with tests.

The deletion (russ, 2026-10-18, superseding the earlier "flag calls to
pid-based wrappers" wording): once every caller holds a pidfd, delete
`syscalls::kill`, `syscalls::waitpid` and any `tgkill` wrapper. The compiler
then enforces the rule, and `//tools:raw_syscalls_test` and `banned_symbols`
keep raw calls out, so no new check is needed. A wrapper survives only if a
caller truly has nothing but a pid (for example a pid read from a file, where
opening `/proc/<pid>` is the alternative to try first), and each survivor is
recorded with its reason beside the wrapper.

Owner: dcfs-implementer. Dependencies: none stated by russ.

## 25.43 Log a SQLite rollback only when it fails (russ, 2026-10-18; queued, not started)

The warning "rolling back a failed transaction failed: ... no transaction is
active" is misleading when SQLite has already rolled the transaction back by
itself, as after SQLITE_FULL. Found by the CI investigation of run
39138000104.

Fix: `UnwindFailedTransaction` (`dcfs/sqlite.cc`, near line 466) checks
`Connection::InTransaction()` and skips the ROLLBACK when the transaction has
already ended. A real rollback failure still logs.

Steps:

1. Test first: a unit test makes a commit fail with SQLITE_FULL, using the
   existing "cache full" abort-trigger pattern in `dcfs/dir_cache_fs_test.cc`,
   and asserts no warning with `ScopedMockLog`. Quote the failing run. A second
   test makes a real rollback fail and asserts that it still logs.
2. Fix `UnwindFailedTransaction` as above.

Test: the two new tests, then `bazel test --config=fast //dcfs/...`.

Owner: dcfs-implementer. Dependencies: none.

## 25.44 Correct the false statements in docs/style.md and AGENTS.md (russ, 2026-10-18; queued, not started; after the rules-index branch merges)

Found by the 2026-10-18 maintainability fact-check. Several statements in
`docs/style.md` and `AGENTS.md` are false about today's tree. Each one either
becomes true (the code or the check is implemented) or is reworded to say it is
planned, with the step that will make it true.

`docs/style.md` (line numbers as of 2026-10-18):

- `layering_check` is said to be enforced (87-91); it is off in
  `tools/style_checks.bzl:74`.
- `format_test` is said to enforce BUILD layout and to run shfmt (1631-1633,
  1677, 1622, 14); `tools/format.py` takes only `.c`, `.cc` and `.h`.
- The matchers `const_local_value`, `char_pointer_string` and the
  function-pointer matcher are described as existing (187-242).
- The `ABSL_FLAG`-outside-`main` `repo_shape` rule (220-222).
- The confession check (1315-1318).
- The injected syscall interfaces (124-131); 25.41 has not started.
- "0 annotations" (165); seven exist.
- `FATAL` (`CHECK`) is listed as a log level (1093).
- `happy_path_nested` is listed as report-only (1074-1076).
- `status_dropped` is missing from the report-only list (77-78).
- The checked directories (70).
- Stale shell and Python numbers (1653-1655).
- The thin-glue ruling is superseded by `no_new_guest_shell` (1708-1713).
- Appendix A rows F1, F2, F6, C3, C13, D2 and N1.
- `-Weverything` is written in the present tense (158-162),
  `test/qemu/README.md` (1744) and `docs/plan/phases/25-style-convergence.md`
  (1671); it becomes true with the `.bazelrc` change or is reworded as planned.

`AGENTS.md`:

- "every test declares `size` and `timeout` explicitly" is false for 72 of 663
  tests: 39 in `formal/`, 14 in `tools/`, 7 in `test/qemu/`, and the rest under
  `third_party/`. Add the missing timeouts, then add a check: the QEMU macros
  already refuse a missing one, so extend that to the `tlc_test` and `py_test`
  macros, or add a `tools/repo_shape.py` rule.

Steps:

1. Count the false statements again against the tree on the day the step
   starts; the line numbers above are from 2026-10-18 and will have moved.
2. For each statement, either implement it (with a test or a check that fails
   first, as the rule requires) or reword it as planned, naming this step or
   the step that will make it true.
3. Add the `size` and `timeout` declarations and the check for the 72 tests.
4. Split `docs/style.md` into the rules (what agents read) and an archive of
   reasons and rulings, and move orchestrator-only text out of
   `docs/plan/process.md`, to cut the fixed reading cost of every dispatch.
   Clerk batch 28, 2026-10-18 (from an outside AI review russ shared that day).

Test: a check that fails on a test that lacks `size` or `timeout`, shown
failing first; the implementer names the commands when the step starts.

Owner: not yet assigned (the orchestrator chooses). Dependencies: the
rules-index branch merges first, because it restructures `docs/style.md` and
`AGENTS.md`.

Also folded in (the same fact-check's stale text outside `docs/testing.md`,
2026-10-18; a small fix job, clerk batch 24): `.github/workflows/ci.yml:316`
says "No threshold gate yet", but the coverage gate exists;
`.github/ci/coverage.sh:9` says "not 0.1 or more above it", but the gate passes
a rise; `tools/mutation/README.md:182` says "survivor ... 1 per push", but
survivors are findings and only exit 2 fails; and `AGENTS.md` and `docs/rules`
still mention `formal/findings/`, which was removed with 12.6b (5dcbdca). Each
becomes true or is reworded as planned, as above.

## 25.45 Mechanize what reviewers keep finding (russ, 2026-10-18; in progress: items 2 and 3 merged 2026-10-19; most of the rest done later)

Status, checked 2026-12-28: items 4 and 5 done 2026-10-23 (1e6fade41), and item
6 the same day (405570a87). Item 1 was built another way: a kernel citation
names a file and a symbol, never a line (5d97f1c79, 2026-11-06), and says which
test pins it (7a9c686d1, 2026-12-25). The check for pasted UAPI constants is not
built; row F1095 has a part of it. 7.6b is not done: buildifier, shfmt and
shellcheck are not pinned.

Status (2026-10-19): item 2 merged b1349d6e (the 80-column rule and the
split-span rule in `repo_shape`), item 3 merged e716d5dc
(`commit_subjects.sh` width and trailer checks), with the follow-up wrap
acff136c. The 80-column rule landed before two commits that added long lines,
so `repo_shape_test` failed briefly on main until acff136c.

Russ, 2026-10-18: "are there things the reviewers are finding that we can
automate mechanically?" The ledger analysis (311 review-findings rows, 106 of
them marked "could" be mechanical) says yes. Build these in order, each a
`tools/` check with its own failing-first test:

1. Kernel-citation checker (about 34 findings, M). Every `path:line` citation of
   the kernel carries the tested kernel's version and exists in it; the cited
   line is anchored to the named symbol within +-N lines; a bare kernel
   function name next to a kernel path is refused. This is 25.39 item 3,
   pulled forward. Source decided (russ, 2026-10-19: "Pinned tarball sounds
   fine. We can even pin it to the exact kernel we're using for the tests."):
   a Bazel-pinned kernel.org stable tarball of exactly the test kernel's
   version (after 24.2, Alpine v3.22's `linux-virt` 6.12.x); one version
   setting drives both the test kernel and the citation source, so they bump
   together. The checker runs when docs change. Doc kernel citations cite the
   tested kernel's `file:line`; citations to upstream master (for example in
   `notes/kernel-patches.md`) carry a skip marker (the orchestrator's
   proposal; russ may ask for a second pinned source instead). Prerequisite:
   24.2.
2. `repo_shape` 80-column rule for `*.md`, `*.py`, `*.sh` and `BUILD` files,
   outside fences, tables and URLs, with a shrink-only allowlist; plus a rule
   refusing a backtick span split across lines (about 18 findings, S).
3. `.github/ci/commit_subjects.sh`: subject at most 72 columns; body lines at
   most 72 columns outside quotes and URLs; `Co-Authored-By` present; "Failing
   first" in the body of a test-first commit (about 11 findings, S).
4. `repo_shape` comment rules: no step numbers in code comments; no comment
   block longer than 10 lines above a declaration; no first person in
   `docs/style.md` or the reference docs (about 8 findings, S).
5. A clang-query matcher for const non-reference scalar locals (about 6, S-M).
6. A PreToolUse hook on Bash for subagents that refuses `bazel ...|` piped
   into `tail`, `head` or `grep` when chained with `&&` (the rule is
   `rule-no-pipe-bazel`, which the hook enforces; `set -o pipefail` or a
   separate command is allowed), with a self-check test. The 17.2e final
   round's Bazel log had about 35 such pipes, once as `bazel test ... | tail
   -1 && git commit`, which commits even when the test fails. With
   `--config=agent` in lanes the pipes are unnecessary anyway. Clerk batch 28,
   2026-10-18, from the 17.2e final round's log (russ: "let's learn from its
   mistakes"); mechanical first, after the 2026-10-23 reset.

Then: pasted UAPI constants (M), and finishing 7.6b (shfmt, shellcheck and
buildifier). Together these should cover about 20% of the should and nit
findings (55-65 of 294). The rest are stale numbers and doc accuracy, which
need judgement and stay with reviewers.

Test: each check fails first on a fixture that carries the finding, and passes
on the tree once the existing findings are fixed or allowlisted.

Owner: not yet assigned (the orchestrator chooses). Dependencies: none for
items 1 to 4; item 1 needs `~/Sources/linux` at the pinned tag.

## 25.46 Audit the kernel invariants dcfs relies on, and pin each one (russ, 2026-10-18; queued, not started)

Why the miss, for the record (russ, 2026-10-18: "why did we miss
fadvise(WILLNEED) until now? Incomplete model?"): the TLA+ model covers the
metadata write-through protocol, not which kernel requests reach dcfs on which
handles (passthrough is not modelled); the differential tests compare results,
and a hint changes no result, only caching; and no inventory of entry points
existed. Step 5 is that inventory.

Russ, 2026-10-18: "For this and everything else that we're relying on kernel
invariants like this, add a test." A kernel invariant that lets dcfs skip work
or decide a result needs a native `kernel_facts_test` case citing `path:line`
(Linux v7.3-rc7) ([`docs/style.md`] section 2, `rule-kernel-invariants-pinned`).

Steps:

1. Find the reliances. Grep the citations of "Linux v7.3-rc7" in `dcfs/` and
   list each one that lets dcfs skip work or decide a result.
2. For each reliance with no `kernel_facts_test` case, add the case and cite
   the kernel path and line in it. A reliance whose test cannot run natively is
   listed with its reason in the step's "As built" notes.
3. Check that the weekly noisy job runs every case (`kernel_facts_test` runs
   only in the weekly workflow, `rule-kernel-facts-weekly`).
4. Recording FUSE server fixture (russ, 2026-10-18: "Yes. Queue the recording
   FUSE server fixture."): a `testonly` recording FUSE server (libfuse
   passthrough that logs every request: opcode, valid and flags bits, pid,
   uid, gid), used by `kernel_facts_test` to pin, with dcfs out of the loop,
   every FUSE-module behaviour dcfs relies on:
   - `FATTR_KILL_SUIDGID` on truncate only for a caller without `CAP_FSETID`,
     and always on an id-changing chown (fs/fuse/dir.c:2231-2243);
   - under `KILLPRIV_V2`, a non-`CAP_FSETID` write arriving as an empty SETATTR
     with the kill bits and mode dropped (fs/fuse/dir.c:2340-2342, 2248);
   - `REMOVEXATTR` of `security.capability` before that SETATTR;
   - `SB_NOSEC` under V2;
   - `kiocb_modified` on fallback writes (fs/fuse/file.c:1518);
   - a caller outside the server's pid namespace arriving as pid 0
     (fs/fuse/req.c:13);
   - passthrough writes using the daemon's credentials.
   Citations as `path:line (Linux vX)` at the tested kernel.
5. "What the backing does" entry-point table (russ, 2026-10-18: "why did we
   miss fadvise(WILLNEED) until now?"): every VFS entry point a program can use
   on a dcfs file, with, for each one:
   - the `struct file_operations`, `inode_operations` and
     `address_space_operations` of FUSE at the tested kernel, plus fadvise,
     readahead, madvise, sync_file_range, the FS_IOC_* ioctls, mmap flags,
     O_DIRECT, and the copy, clone and dedupe ranges;
   - how it reaches the backing under dcfs: passthrough, fallback served by
     dcfs, or not forwarded;
   - whether the backing's behaviour is reproduced, including side effects
     such as cache warming and readahead;
   - the test or kernel-facts case that pins it.
   Gaps become steps. Differential tests for hint syscalls compare side
   effects (cachestat residency), not only results.

   The side-effect checks take no sleeps, timers or waiting for I/O to settle
   (russ, 2026-10-18: "a non-timer / more deterministic way to measure the
   side effects is needed in the differential tests."). They observe side
   effects only as events or as state reached after an ordering barrier: dcfs's
   own backing-syscall trace (`syscall_traces` / `BackingCall`); a
   `cachestat(2)` snapshot taken after a synchronous, always-sent FUSE
   request that orders the background READ; guest ftrace tracepoint counts
   filtered by inode where the kernel's side must be seen. Never cgroup
   `io.stat` byte or request counters, which move with load (the 26.41
   lesson). The same rule as 23.19.

Test: each new case fails first on a deliberately wrong expectation, then passes
on the pinned kernel; the step names the commands when it starts.

Owner: not yet assigned (the orchestrator chooses). Dependencies: none.

**Split into reviewed slices (backlog order, russ, 2026-10-19: "Yes I approve
proposal 2 as a whole."; `process.md` `rule-reviewed-slices`).**
- **25.46a** steps 1-3: the reliances, the pins and the inventory. No
  prerequisite.
- **25.46b** the recording FUSE server. Prerequisite: 25.46a; feeds 12.27
  items 11-12 and 23.19.
- **25.46c** the entry-point table. Prerequisite: 25.46a.

## 25.47 Procedures as skills and scripts (russ, 2026-10-18; done)

Status, checked 2026-12-28: done 2026-10-23 (34545cafb).

russ, 2026-10-18: "Do the dashboard-upload skill, and schedule the rest for
after the Friday reset." The dashboard-upload skill is done separately and is
not part of this step.

Status (2026-10-19): the Stop hook merged 5632b3ae (2026-10-18). It is silent
for dashboard news, blocks only for the clerk queue, and the PostToolUse hook
carries both reminders; uploads do not mark lanes. The rest of the step is
still queued.

Skills under `.claude/skills/` link rule anchors and never restate rules (the
attribution check covers them). Scripts under `tools/agents/` come with tests.

1. Skill: clerk batch. Drain the queue; files a branch is editing are
   off-limits; rule anchors and one index entry for each rule changed; one log
   entry per batch; commit pending ledgers; subject format; the rule-index
   check.
2. Skill: recording review findings. Line format; `review_findings.py add`;
   step labels; outcomes at merge.
3. Skill: review and fact-check briefs. The correctness reviewer, the style
   reviewer and the document fact-checker: what each checks, the findings
   block, the verified-correct list, and which indexes each reads.
4. Script: merge a lane branch. Fetch from the lane clone; fast-forward when
   possible, and always when `.git-blame-ignore-revs` hashes must survive, else
   cherry-pick; subject check; clear the lane state.
5. Script: set up a lane for an agent. Fetch main into the separate clone,
   `checkout -B`, `user.bazelrc` present.
6. Script: one quota reading that prints Claude (`claude_usage.py`) and agy
   (`agy -p '/quota'`) together, folded with the queued `dashboard_lanes.py`
   quota fix.
7. Script: the plan census. `dashboard_lanes.py` regenerates
   `~/.cache/dcfs-dashboard/plan.json` (step, phase, title, state, evidence)
   from `docs/plan/phases/*.md` and `log.md`, and adds `plan` to `DATASETS`
   so the hook tracks it and `mark-uploaded` accepts it. It replaces
   process.md's hand-maintained plan.json, which went stale from 2026-10-17
   22:00Z because the orchestrator never updated it on merges; that stale
   dataset makes the Dashboard type's toolbar read "Updated 1d ago". (The
   dashboard page, files/index.html v10, now shows its own "Last updated"
   line from the newest datasets `updated.at`.) Clerk batch 27, 2026-10-18.
8. Stop-hook nudge: `dashboard_lanes.py` counts dispatch-ledger rows by
   `task_class` per day and, on the second manual run of the same class with
   no script or skill for it, prints "second manual <class> today: mechanize
   it" (the mechanical-first rule, process.md). Clerk batch 27, 2026-10-18.
9. `review_findings.py`: a `checks-owed` subcommand lists every row with
   `mechanizable=could`; the clerk adds each new kind to 25.45's list, so no
   mechanizable finding is lost. Clerk batch 27, 2026-10-18.
10. Per-step spend metric. At merge the clerk sums every dispatch-ledger row
    for the step (implementer, fix rounds, reviews, clerk work, and the
    orchestrator's share apportioned by time) and converts the sum to "% of
    week per merged step" using the quota readings; a weekly dashboard chart
    shows it. Needs the token capture on branch ledger-token-capture. Clerk
    batch 28, 2026-10-18 (outside AI review, 2026-10-18).
11. Stop hook nags instead of blocking: a blocking hook forced 30 or more
    orchestrator turns on 2026-10-18. Dashboard refreshes are batched, and the
    quota read happens inside the hook. Clerk batch 28, 2026-10-18.
12. A measured trial of the style reviewer at medium effort for routine
    steps, once tokens are recorded (item 10's data), compared with high on
    the same steps. Clerk batch 28, 2026-10-18.
13. Scoped style check for the inner loop: `bazel run //tools:style_check --
    <changed files or targets>` runs clang-tidy and the matchers only on the
    given translation units. The repo-wide `//tools:style_checks_test` (a
    repo-wide clang-tidy aspect and matchers) cost 8 to 10 minutes per
    uncached run, and the 17.2e final round ran it about 12 times in its edit
    loop (about 35 of 52 Bazel minutes). Add to `rule-quiet-output` that the
    repo-wide style test runs once before reporting. Clerk batch 28,
    2026-10-18, from the 17.2e final round's log.

*Test:* the scripts come with tests under `tools/agents/`.

**Split into reviewed slices (backlog order, russ, 2026-10-19: "Yes I approve
proposal 2 as a whole."; `process.md` `rule-reviewed-slices`).**
- **25.47a** hooks and the scoped style check.
- **25.47b** skills.
- **25.47c** scripts (merge lane, quota, census).
- **25.47d** metrics.

## 25.48 Foreman single mode (russ, 2026-10-19; done, fa037f4a..1565b72d)

russ, 2026-10-19: "foreman's purpose was to have an orchestrator in Gemini
as well. Maybe we should have both an in-gemini orchestrator and a
non-orchestrator mode? foreman.py also was extended to not be subject to the
30 minute timeout, so we do need to keep using it."

This replaces the research mode this section described earlier on 2026-10-19
(a `--read-only` flag alone). `tools/agents/foreman.py` gets two modes:

1. Orchestrator mode, the default: today's worker, plus review and fix rounds.
2. `--single`: one held-open worker session, with no review and no fix
   rounds.
3. `--read-only` combines with `--single` only: agy plan mode, no branch
   setup, and its text, minus the JOB-COMPLETE line, is saved as `report.md`.
4. Foreman records its session in `tokens.json` and adds the ledger row
   (25.49d).

Owner: dcfs-implementer. Dependencies: none.

*Test:* `//tools/agents:foreman_test` covers both modes and the
`--single --read-only` combination.

Process note (2026-10-19, from the slice 2 review): the implementer wrote
slice 2's tests and code in one pass, so the failing-first evidence had to be
recovered by running the tests against slice 1's code. Queued as 25.52.

## 25.50 `clerk-queue add` rejects flags (done 2026-10-19, cef83075..626595ad)

Done 2026-10-19 by Gemini 3.8 Flash through foreman orchestrator mode, the
first step done on Gemini under rule 12; review by Sonnet, two nits fixed in
75addafd before merge (cef83075, 626595ad on main).

`clerk-queue add --help` queued the literal item `--help`, which reached
clerk batch 34 (orchestrator's queue, 2026-10-19).

1. `clerk-queue add` in `tools/agents/dashboard_lanes.py` rejects any
   argument that starts with `-` and prints its usage line,
   `clerk-queue add TEXT...`.
2. A test in `tools/agents/dashboard_lanes_test.py` fails on the current code
   first, then passes.

Owner: not yet assigned (the orchestrator chooses). Dependencies: none.

*Test:* `dashboard_lanes_test.py` covers the refused flag.

## 25.51 `repo_shape` CLI runs its test's checks (done)

Merged `64eadc13` and predecessors (inventory, 2026-10-24); the CLI
parity work below is delivered, not a remaining queue job.

`python3 -I tools/repo_shape.py` does not run `tracked_problems` (long_lines,
split_code_spans), which `//tools:repo_shape_test` runs. Clerk batch 34
passed the CLI with 84 long lines and turned main's tools tier red
(2026-10-19).

1. The CLI runs the same checks as `//tools:repo_shape_test`.
2. A test in `tools/repo_shape_test.py` fails on the current code first: a
   long line makes the CLI exit nonzero.

Owner: not yet assigned (the orchestrator chooses). Dependencies: 25.45 item 2
(merged b1349d6e).

*Test:* a long line fails the CLI.

Status (2026-10-19): before this step `tools/repo_shape.py` had no `main()` and
checked nothing when run, so every "repo_shape clean" report from the CLI
before 2026-10-19 was meaningless; only `//tools:repo_shape_test` checked. The
slice review of 2026-10-19 is in `review-findings.tsv`.

## 25.49 Subagents delegate down (russ, 2026-10-19; done, 1887e3ea..fe4f9953)

Done 2026-10-19: 25.49a merged 8779ff6d; 25.49d merged 17e1a466 and da80d74e;
items 2 to 4 merged 1887e3ea..fe4f9953. russ, 2026-10-19: "I'd like it if
our subagents started doing this too, and themselves leveraging dumber
agents for more of the menial work"

1. A rule in `docs/plan/process.md` with an index line in
   `docs/rules/index-process.md`. Each `.claude/agents/*.md` names the
   delegation tool.
2. foreman `--parent` and `--min-weekly-pct` (default 1, refuses on an
   empty or unreadable weekly pool; a refusal creates nothing and is final).
3. Briefs carry a decomposition section; step reports carry a `Delegated` line.
4. Measure in the ledger: parent tokens with and without delegation.

Status: item 1 (the rule, `rule-delegate-down`, and the agent definitions)
and the `dcfs-foreman` skill are done by 25.49a. Items 2 and 3 are done by
1887e3ea..fe4f9953: the `--parent` token and the weekly-pool check in foreman,
and the decomposition section in `process.md` dispatch rule 2.

Item 4 (measure) is the `dashboard_lanes.py ledger by-parent` report, which
totals a step's own tokens against its delegated ones. 25.49d writes
`tokens.json` and one ledger row per foreman run, with tokens = total +
cache_read, as Claude rows count them. Gemini subagent tokens are inside the
session total and not attributable to a subagent.

Process note (2026-10-19, from the slice 2 review): slice 2's four added tests
pinned existing behaviour, so none fails on the old code first. Slice 1's
fixes: all of their tests other than the 14.5% case also passed on the old
code.

Owner: not yet assigned (the orchestrator chooses). Dependencies: 25.48.

*Test:* `tools/agents/foreman_test.py` and `dashboard_lanes_test.py` cover
the `--parent` token, the weekly-pool refusal and the by-parent report.

### 25.34 as built (dcfs-implementer, 2026-10-17)

- Helpers: `test/qemu/guest/guest.h` (`DcfsMount::{Start,Unmount,Crash,Log}`,
  `InChild` with an optional `Identity`, `Snapshot`, `CompareTrees`,
  `ExpectSameAsBacking`, `Mkdir`, `WriteFile`); a command runs through
  `testonly::RunCommand` (argv, no shell, `dcfs/testonly/process.h`, built on
  the `syscalls::` fork/execv/waitpid wrappers). `InChild` carries the child's
  Status whole (payloads included) with `testonly::SerializeStatus` and
  `ParseStatus` (`dcfs/testonly/status_wire`, a protobuf). Tested by
  `//test/qemu:guest_test`.
- `qemu_cc_test` gained `dcfs = True` (the dcfs binary at `/test/data/dcfs`)
  and a disk's filesystem type (`/test/disk0` holds `vdb:xfs`, device and type;
  guest/init mounts that type), so a port can run on ext4, xfs and btrfs.
- First port: `guest/removed.sh` (197 lines) is
  `//test/qemu:removed_test_{ext4,xfs,btrfs}` (`removed_test` aliases
  ext4). The testutil subcommands only it used were deleted; `removed-link`
  and `tmpfile-link` stay in testutil for `copy.sh` and are duplicated in the
  C++ until `copy.sh` ports.
- The rule: `docs/style.md` section 4, `AGENTS.md`, and
  `tools/repo_shape.py` `no_new_guest_shell` with
  `tools/repo_shape_guest_shell.txt` (shrinks only).
- russ (2026-10-17): no separate directory; the sources are in
  `test/qemu/guest/` beside the scripts and the targets in
  `test/qemu/BUILD.bazel` (a BUILD file in `guest/` would move every `guest/`
  label of that package, `guest/init`, the globs, into another package). The
  raw-syscall scan and `style_checks.py` cover `test/qemu/guest/*.cc`; the
  scenarios call the `syscalls::` wrappers, and `truncate`, `poll` of several
  descriptors, `pidfd_open`, `setresuid` and `setresgid` were added.

Follow-ups, in order of value (edits in git history, then size; every one
needs only the helpers above plus what is named):

1. 25.34a `lib.sh` (446, 32 edits): goes as the scripts leave it; its
   `snapshot`, `list_names`, `start_daemon` are `guest.h` today.
2. 25.34b `write.sh` (809), `rename.sh` (563), `lifecycle.sh` (481),
   `create.sh` (460), `setattr.sh` (426): `DcfsMount`, `ExpectSameAsBacking`;
   rename and lifecycle also `Crash`; setattr needs a `Stat`-comparing helper.
3. 25.34c `nfs.sh` (735), `nfs_backing.sh` (376): a Debian chroot and an NFS
   server; need a chroot (`testonly::RunCommand`).
4. 25.34d `mount_dcfs.sh` (905), `mount_dcfs_systemd.sh` (961),
   `systemd_install.sh`/`systemd_run.sh`: the mount helper with options, a
   systemd image; `testonly::RunCommand` throughout.
5. 25.34e `fault_power.sh` (708), `fault_ace.sh` (724), `fault_recover.sh`
   (714), `fault_shutdown.sh` (675), `fault_freeze.sh` (462), `fault_lib.sh`
   (257), `fault_dcfs_lib.sh` (220), `fault_backing.sh`, `fault_cache.sh`,
   `fault_selftest.sh`, `crash.sh` (305), `power.sh` (256): `Crash`, a power
   cut helper (the harness), dm-flakey/dm-log-writes, `Snapshot`/
   `CompareTrees`; 26.36 is editing some of these.
6. 25.34f `credentials.sh` (570, after 17.2e), `cache_permissions.sh` (473):
   `InChild` with `Identity`.
7. 25.34g `sqlite_durability.sh` (941) and its lib, `handles.sh` (446),
   `release_leak.sh` (193), `destroy.sh` (165), `boot.sh` (212),
   `readonly.sh` (315), `syscall_traces.sh` (407), `strace_lib.sh` (383),
   `xfstests*.sh`/`pjdfstest*.sh`/`sibylfs*.sh` (suite runners: thin glue that
   `exec`s the suite may stay shell), `stress*.sh`, `bench*.sh`, `idle*.sh`,
   `memory.sh`, `atime.sh` (213), `copy.sh` (259), `passthrough.sh` (247),
   `readdir_boundary.sh` (238), `boundary.sh` (268), `names*.sh`,
   `enospc_*.sh`, `cancel*.sh`, `request_counts.sh`, `quiet_kernel.sh`,
   `noisy_kernel.sh`, `help.sh`, `invariant_checks_on.sh`, `ram_disks*.sh`,
   `kernel_bug_repro.sh`, `casefold_tune_oops.sh`.
8. Host-side `test/qemu/*_test.sh` (run_qemu_verdict_test 599,
   run_qemu_cost_test 396, strace_lib_test 263, xfstests_gate_test 243, ...):
   Python or C++, not part of this family.

## 25.52 Mechanical test-first evidence (done 2026-10-19, 81299351..d82f8168)

Orchestrator's proposal, not russ's words. Source: 25.48 on 2026-10-19, where
the implementer wrote tests and code in one pass twice in one step, and the
failing-first evidence had to be recovered by hand.

1. Each slice's first commit adds or changes only tests.
2. `tools/test_first_tool` (C++, `//tools:test_first_tool`, logic in
   `tools/test_first.{h,cc}` and `tools/test_first_cli.{h,cc}`, process runner
   in `tools/process_runner.{h,cc}`) is run by the orchestrator per slice at
   merge and checks that the slice's test targets FAIL at its first commit and
   PASS at its last, printing the failing test names for the merge record. Exit
   code 0 is accepted and 3 rejected. Any other code means no verdict: 2 when
   the check could not be made or the usage is wrong, and 1 for a flag Abseil
   does not know.
3. Commits on main stay green: the orchestrator cherry-picks each slice squashed
   after the check, one commit per slice (process.md rule-reviewed-slices 4a).

Design decisions:

- **Slice boundaries are explicit.** `--first=REV --last=REV`, one slice per
  run. A `Slice: N` trailer was rejected because it adds a convention every
  agent must remember, and the slice report already names the commits.
- **Test-file table.** One table in `tools/test_first.cc`: `_test.cc`,
  `_test.py`, `_test.sh`, directories `testdata/` and `testonly/`, the trees
  `test/`, `formal/known_bugs/`, `formal/limitations/`, and `BUILD.bazel`. Any
  other file in the first commit rejects the slice.
- **Targets.** Found with
  `bazel query 'kind("(cc|py|sh)_test", rdeps(//..., set(labels)))' --keep_going`
  at the first commit. Exit 3 (partial: a rule of the first commit does not
  load) means the targets are found at the last commit instead and counted as a
  build failure at the first.
- **Passing targets.** A target that passes at the first commit is reported
  (`passed at first`). The slice is rejected only if that target's own test
  source changed in the commit, or if nothing failed.
- **Build failure at the first commit.** Accepted and labelled `build failed`,
  with the first five `ERROR:` lines quoted for the reviewer to confirm. Refused
  when no `ERROR:` line names a changed test file or an owning target.
- **BUILD files.** A touched `BUILD.bazel` is read as rules
  (`bazel query //pkg:all --output=build` at the first commit and at its parent,
  compared by rule name, comments and `generator_location` ignored). Every new,
  changed or removed rule must be a `*_test`, a `test_suite`, `testonly`, or
  generated by a test, except that a filegroup whose srcs differ only by test
  files (same kind, visibility unchanged) is allowed; a rule that was production
  may not become testonly; no visibility may change.
- **Safety.** It refuses a dirty tree and a first commit that is not an ancestor
  of the last. It always checks the starting branch out again, also when Bazel
  breaks.
- **Injection.** git and Bazel run through an injected `CommandRunner`, so the
  logic is unit-tested with a scripted runner (`//tools:test_first_test`,
  `//tools:test_first_cli_test`), the real runner is tested over busybox in the
  guest (`//tools:process_runner_test`), and `main` as a program
  (`//tools:test_first_main_test`).
- **Main stays green.** The orchestrator squashes each slice when cherry-picking
  and quotes the report in the commit body (process.md rule-reviewed-slices 4a).

Accepted by hand on the real branch: `--first=7ff2e36f --last=dd5e3b38` gives
ACCEPTED (build failed at the first commit with
`target '//tools:test_first' does not exist`, passed at the last), and
`--first=dd5e3b38 --last=110658d9` gives REJECTED (the first commit touches
`tools/test_first.cc`).

Placed in M0 right after 25.49 items 2-4 (`README.md`, Queue item 2a).

Owner: not yet assigned (the orchestrator chooses). Dependencies: 25.49d
merged (da80d74e).

*Test:* the tool fails a slice whose test targets pass at its first commit, and
accepts a slice whose targets fail there and pass at its last commit.

## 25.53 One run-a-program helper (done 2026-10-19, 75f49e8b..4d25bdb5)

Orchestrator's proposal, not russ's words. Source: 25.52's review of
2026-10-19 (`review-findings.tsv`, slice 2), which found `tools/process_runner`
reinventing `RunProgram` and `ReadAll` from `dcfs/fsck.cc`. This is the
reinvented-helper class the backlog analysis named as the main leak.

1. One shared helper runs a program (fork, socketpair, dup2, execv, wait) and
   reads its output with a Status, used by `dcfs/fsck.cc` and
   `tools/process_runner`.
2. The duplicate is removed from both callers; no behaviour changes.

Placed in M0 after 25.52 (`README.md`, Queue item 2b). Owner: not yet
assigned (the orchestrator chooses). Dependencies: 25.52 merged.

*Test:* the existing `dcfs/fsck` and `process_runner` tests pass unchanged
on the shared helper, and `dcfs/subprocess_test.cc` covers the helper's error
paths (helper: `dcfs::RunProgram` and `ReadAll` in `dcfs/subprocess.h`; the
door-free read is `syscalls::read_own`).

Merge record (clerk batch 44, 2026-10-19): merged as 75f49e8b..4d25bdb5, each
tests-only commit squashed into its code commit; the step branch `step-25.53`
keeps the evidence and also carries six 25.52 test_first fixes. Delegation: a
Gemini Flash-low survey (117k tokens); its claims held. `test_first_tool`
rejected the first split (the tests-only commit added the production
`//dcfs:subprocess` library and changed `//dcfs:fsck`), which led to the fixes.

## 25.54 Denied dashboard asset (orchestrator's proposal, done 2026-10-19)

Orchestrator's proposal, not russ's words. Source: the 2026-10-19 dashboard
upload. The auto-mode classifier denied some asset uploads intermittently
(`[Public Data-Sharing Upload]`, `[Data Exfiltration]`, even with russ's
Artifact allow rule). The `dcfs-dashboard-upload` skill uploads every asset
before one ArtifactData batch, so a denied upload left the assets already
uploaded unwritten and nothing updated (lanes, quota, sloc and plan became
orphans; budget and ci were denied).

1. A denied upload stops further uploads but does not stop the batch write.
2. The batch writes, and marks uploaded, the datasets whose assets succeeded,
   and reports the denied ones.

Placed in M0 (`README.md`, Queue item 2c). Owner: not yet assigned (the
orchestrator chooses). Dependencies: none.

*Test:* a run with one injected denial writes and marks the other datasets
and names the denied one.

Done 2026-10-19 (05008e7f). The `dcfs-dashboard-upload` skill uploads assets
one at a time; a denial stops further uploads without working around it,
the batch write and mark-uploaded still run for the datasets that uploaded,
and the denied names are reported. Written by Gemini 3.8 Flash via foreman
(orchestrator mode, `--parent 25.54`); the orchestrator reviewed it (the
Gemini review hit a quota error) and found no findings. `mark-uploaded`
already accepted a subset, so no code under `tools/` changed.

Follow-ups (clerk batch 51, 2026-10-19). The skill's partial-upload path
worked on its first real use: the `lanes` upload was denied as
`[Data Exfiltration]`; the skill stopped, wrote nothing and reported. The
other finding is queued as 25.59.

## 25.55 Own fds read door-free (orchestrator's proposal, 2026-10-19; folded into 25.57)

Folded into 25.57 (clerk batch 47, 2026-10-19): the door moves to `backing::`,
the thin `syscalls::` wrappers own the man-page names (today's
`syscalls::read_own` becomes `syscalls::read`), and the call sites on dcfs's
own fds are the shrink-only allowlist of 25.57's new check. Do not start this
step on its own; the text below is the history.

Orchestrator's proposal, not russ's words. Source: the 25.53 slice 1 review
(`review-findings.tsv`, question on the pipe read in `dcfs/subprocess.cc`).
Style 1.6's door paragraph says the BackingDoor guards backing syscalls and
dcfs's own fds use the door-free `syscalls.h` calls, so a poisoned daemon
still works. But `dcfs/startup_channel.cc` and the proc_file reader read their
own fds through `syscalls_backing`'s `read`.

1. `dcfs/startup_channel.cc` and the proc_file reader read through the
   door-free read that 25.53 adds.
2. `dcfs/syscalls_backing_users.txt` shrinks to match; no behaviour changes.

Placed in M0 (`README.md`, Queue item 2d). Owner: not yet assigned.
Dependencies: 25.53 merged.

*Test:* `//tools:syscalls_backing_users_test` passes with the shorter list,
and the startup and proc_file tests pass unchanged.

## 25.56 qemu_test.bzl refusal tests (orchestrator's proposal, done 2026-10-19)

Orchestrator's proposal, not russ's words. Source: the 5.18 implementer's
review (`review-findings.tsv`, 5.18), which found that `qemu_test.bzl` refuses
bad calls and no test pins those refusals.

1. Each `fail(...)` in `test/qemu/qemu_test.bzl` gets an analysis test that
   makes the bad call and asserts the refusal. Today's refusals include
   `ram_disks` with a disk named `vda`, `ram_disks` with a SCSI disk, and the
   others the file has.
2. The tests are mechanical: no change to the refusals' behaviour.

Placed in M0 (`README.md`, Queue item 2e). Owner: not yet assigned.
Dependencies: none.

*Test:* each refusal test fails if its `fail(...)` is removed, and passes on
the current code.

Done 2026-10-19 (afe0b169..5420d7c4). The 14 loading-time refusals in
`test/qemu/qemu_test.bzl` and `qemu_cc_test.bzl` became pure functions in
`test/qemu/refusals.bzl` (same conditions, order and messages, verified side
by side), pinned by `//test/qemu:refusals_test` (skylib unittest: exact
messages, accept cases, mutation evidence for each check). A refactor plus
strengthened tests, so `test_first_tool` did not apply (process rule 4a).
Review by Sonnet at merge: four nits (review-findings.tsv, 25.56), three
test gaps closed before merge and one commit-message count corrected at
merge.

## 25.58 CamelCase function names (orchestrator's proposal; done 2026-10-19)

Orchestrator's proposal, not russ's words (clerk batch 49). Source:
`docs/style.md` `rule-function-names` (CamelCase functions and methods;
lower-case man-page names only on `Syscalls` members) is enforced by no tool.
`.clang-tidy` enables `readability-*` but gives `readability-identifier-naming`
no `CheckOptions`, so it checks no case at all; today's code relies on review.

1. Configure `readability-identifier-naming` in `.clang-tidy`: `FunctionCase`
   and `MethodCase` CamelCase, plus the other cases `docs/style.md` fixes
   (classes, constants `kName`, members `name_`).
2. The syscall-wrapper exception is expressed mechanically: an ignored-regex
   scoped as tightly as clang-tidy allows, or a clang-query check that
   lower-case functions occur only in today's `syscalls::` namespace and,
   after 25.41, in `Syscalls` implementations. The step picks the form.
3. Fix or allowlist the existing violations. The allowlist shrinks only.
4. Placed in M0 before 25.57, so the renames of 25.57 land under enforcement
   (`README.md`, Queue item 2e1). Cross-referenced from 25.41's
   naming-mechanics bullet, which decides the lower-case `Syscalls` members,
   and from 25.39 (mechanize every style rule).

Owner: not yet assigned. Dependencies: none.

*Test:* a fixture with a lower-case function outside the exception fails the
check (test first, on the current config); the current tree passes with
whatever the allowlist records.

Record (clerk batch 51, 2026-10-19). Slice 1's review (Sonnet, fix first;
ran the pinned clang-tidy and clang-query 22.1.8 on probes) is in
`review-findings.tsv`. russ's ruling on accessors (2026-10-19): "Google's
style guide stands. Lowerecase getters and setters are permitted." So
accessors and mutators may be lower-case: a getter is a member function
with no parameters, a setter is `set_x` with one parameter, as the
`function_names` matcher recognizes them. `docs/style.md`
`rule-function-names` says so; this step's branch makes that edit, not the
clerk.

Ruling (russ, 2026-10-19, clerk batch 52): "I'll pass a rule that overrides
the Google style guide. Unprefixed names are allowed if they mirror
Google-internal names. RET_CHECK (and friends like RET_CHECK_EQ),
RETURN_IF_ERROR, ASSIGN_OR_RETURN, etc., all mirror Google internal names."
Implemented in this step as `docs/style.md` `rule-macros-discouraged`: the
`DCFS_` prefix is enforced by clang-tidy, and the mirrored names are exempt by
the config's ignore regex. Round 2 (same Sonnet reviewer, merge after fixes) is
in `review-findings.tsv`.

Macro rulings (russ, 2026-10-19, clerk batch 53): header guards are approved
and exempt in general, outside the list. The Google-internal mirrors are
approved. The orchestrator may approve internal helpers of approved macros
(russ: "you have my permission to approve on your own without asking me").
Macro names owned by a third-party library are exempt from approval and the
prefix.

Macro checks (russ, 2026-10-19, clerk batch 53, on
`cppcoreguidelines-macro-usage`: "I knew cppcoreguidelines-macro-usage only
covers some kinds of macros. That one likely should go un-exempted, as it's
calling out macros that can be implemented using other language features
instead. ... I'd been expecting a new check to get implemented (or some
different, more strict one) for our policy. ... but also I want
cppcoreguidelines-macro-usage in addition, with only obvious allowances
(third-party macros, etc.), so likely a much smaller or zero-sized
allowlist."). Two checks: (A) a source scan enforces approval for every
macro, recognizes header guards by their structure, and reports stale
entries; (B) `cppcoreguidelines-macro-usage` allows only third-party names
and macros no language feature can express, each with a reason. Replaceable
macros are converted in this step, which takes in 25.63's removal-candidate
conversions. Follow-up: 25.64.

Merged to main 2026-10-19 as 10 squashed commits, 57bb615e..99fdde5c (tools
tier 50/50 on main after the merge). Review-findings rows: rounds 1 to 5, all
fixed (the rows' `final` rounds renumbered 3 to 5). `test_first_tool` verdicts
at merge: group 10 ACCEPTED; groups 6, 8 and 9 REJECTED only because their
tests-first commits add non-test filegroups (`cxx_sources`, `all_cxx_sources`)
or edit tidy fixtures (25.60 covers both). Follow-up: 25.65 replaces the
macro scan with a native clang-tidy check.

## 25.63 Carried third-party copies (done, 58886186)

russ, 2026-10-19: "unmodified third-party code we carry copies of (like
fhtest.c) is exempt from all of our rules. However, if we need to modify the
code at all, it must all be changed to match our rules (including TDD
testing!!!!)." The rule is `docs/style.md` `rule-carried-third-party`.

1. Inventory every carried third-party copy: `fhtest.c`, the other `.c` files
   under `tools/` and `test/qemu/`, and anything under `third_party/`. Record
   each copy's upstream source, pin, sha256 and whether it is modified (in a
   README or a table the check reads; the step picks the form).
2. A mechanical check: an unmodified copy matches its recorded upstream hash,
   and every check skips it. A modified copy is listed as ours and gets every
   check.
3. Removal candidates (superseded, clerk batch 53): the review of 25.58's
   removal candidates against Google's "prefer constants and functions to
   macros" moved into 25.58, which converts the replaceable macros itself
   (`DCFS_BACKSTOP`, `DCFS_INJECT`, `DCFS_SETGROUPS`, `EXPECT_KEPT_UNKNOWN`,
   `EXPECT_HELPER`, the E and F X-macros, and the constants in
   `sql_statements.h` and `invariant_checker.cc`). Nothing here.

Owner: not yet assigned. Dependencies: none.

*Test:* an unmodified copy with one changed byte fails the hash check; a
modified copy with a seeded style violation fails the style check (each fails
first, with no check).

## 25.64 Unneeded macro allowances (orchestrator, 2026-10-19; done 2026-10-20)

Merged to main 2026-10-20 as ef722783 (squashed from 09c2262f and 01b7cc49;
test_first_tool ACCEPTED; tools tier green on main). Cost, cold: the
StyleMacros action totals 524 s against StyleTidy's 1833 s over 138 files
(about +29%), cached per file.

Orchestrator's proposal, not russ's words (clerk batch 53). Follow-up to 25.58
(M0, small, after it), from the macro checks above: a stale allowance is one
no macro needs.

1. `style_checks_test`, which already runs clang-tidy, also runs
   `cppcoreguidelines-macro-usage` once with an empty `AllowedRegexp`.
2. It fails when an allowance in `tools/approved_macros.txt` is never
   reported, a stale allowance.

Owner: not yet assigned. Dependencies: 25.58.

*Test:* an allowance that matches no macro fails the test (fails first, on
the current tree with a seeded stale entry).

## 25.65 Macro approval as a clang-tidy plugin (russ, 2026-10-19; done)

Status, checked 2026-12-28: done. The plugin is bedrock's
`tools/tidy_plugin` (bedrock pull request 92). `bedrock-macro-definition`
reports each macro, also in an `#if` branch that is not compiled, and
`//tools:style_checks_test` compares the names with
`tools/approved_macros.txt`. `bedrock-constant-comment` is the amendment's
check: a constant of a number other than 0, 1 and 2 needs a comment. It does
not read tests, and `tools/style_checks_allow.txt` has 256 rows of it, the
constants from before. The text scan and `scan_covers_cxx` are deleted. The
scan also read files that no target compiles. There were five, all fixtures
(`tools/dedup/testdata/`, `tools/mutation/`, `tools/format_bad_fixture.cc`).

russ, 2026-10-19: "I don't want brittle tools though, so let's schedule a
follow-up (doesn't have to be soon) to reimplement it as a proper clang-tidy
plugin." Applies `docs/style.md` `rule-authoritative-model`: 25.58's macro
approval scan (`tools/approved_macros.py` `scan_problems` and `guard_of`, and
`repo_shape` `scan_covers_cxx`) matches text where clang has the answer.

0. Feasibility probe first: can the pinned LLVM toolchain build and load a
   clang-tidy plugin (headers and libs in `@dcfs_llvm`, `-load`)? If not,
   report what it would cost and stop.
1. A dcfs module plugin hooking `PPCallbacks::MacroDefined` that reads
   `tools/approved_macros.txt`. Header guards and third-party headers come
   from clang, not text matching.
2. The text scan and the coverage rule are deleted.
3. The preprocessor does not see inactive `#if` branches; the step decides
   how to handle that.

Owner: not yet assigned. Dependencies: 25.58, 25.64.

*Test:* an unapproved macro in a fixture is reported, an approved one, a
header guard and a third-party macro are not (each fails first).

Amendment (russ, 2026-10-20: "Agreed"; clerk batch 58): the clang-tidy
plugin also checks that every named constant has a comment above it, read
from the AST's comment attachment. Enforces `docs/style.md`
`rule-numbers-cite-their-source` for the constants 25.72 introduces.

## 25.59 Dashboard plan.json (orchestrator proposal, 2026-10-19; done)

Status, checked 2026-12-28: done 2026-10-23 (743dd51d8).

Orchestrator's proposal, not russ's words (clerk batch 51). Source: the
2026-10-19 dashboard upload. `~/.cache/dcfs-dashboard/plan.json` (the "Plan
steps in order" data) is not in `dashboard_lanes.py`'s `DATASETS` list, so
the normal upload never includes it, and the step-order data rewritten on
2026-10-19 never reached the dashboard.

1. Add it to `DATASETS`, with whatever change and upload hashing the other
   datasets have.

Owner: not yet assigned. Dependencies: none.

*Test:* a changed `plan.json` is reported as changed and is marked uploaded
(fails first, on the current list).

## 25.60 Matcher fixtures count as tests (orchestrator proposal, 2026-10-19)

Orchestrator's proposal, not russ's words (clerk batch 51). Source: 25.58
slice 1. `test_first_tool`'s test-file table (`tools/test_first.cc`) does
not count clang-query and clang-tidy fixtures (`tools/style_matchers/*_bad.cc`,
`*_good.cc` and similar) as test files, so it rejects every matcher step's
tests-only commit. A 25.52 follow-up.

1. Add the fixture pattern to the table.
2. (Added at 25.58's merge, 2026-10-19.) `test_first_tool` accepts a
   tests-first commit that adds a filegroup used only as test data, and
   judges tidy and matcher fixtures as tests.

Owner: not yet assigned. Dependencies: 25.52 merged.

*Test:* a commit touching only a `*_bad.cc` fixture counts as tests-only
(fails first, on the current table); a tests-first commit that also adds a
test-data-only filegroup is accepted (fails first).

## 25.61 The style guide as a directory of rule files (russ, 2026-10-19; done)

Status, checked 2026-12-28: done 2026-10-23 (04f1c69d1).

russ approved 2026-10-19: "Approved, with your suggestion to split it into
three slices." Origin: "Is it worth keeping style guide rulings on things
that are enforced mechanically? ... maybe we split the style guide in two?
One for authors, and one for reviewers?", then "split the style guide into a
directory with a separate file per rule. Then each of the author and
reviewer gets their own index into the directory as their guide ... a
different index to each kind of reviewer", and on external guides "This works
until / unless we decide to shard the Google Style Guide amongst reviewers."
Serves 25.47 (focused review passes); after 25.58.

Design: one file per rule under `docs/rules/` with front matter: `id`;
`kind` (local, enforces, overrides or law); `source` (an anchor in a pinned
external guide, for stubs); `mechanized` (the check target, or none);
`audience` (author, style-review, fact-check, correctness, protocol, ...);
`strength` (rule or guidance). Every index is generated from the front
matter: the authors' guide (also as one generated page in section order),
one index per reviewer kind holding only its non-mechanized rules, and the
mechanized table (rule to check). External guides stay single-sourced in
their pinned copies (`third_party/google_styleguide`; the Abseil Tips of the
Week to be pinned after a licence check). A generator writes one stub per
Google section (no copied text); audience tags are assigned once by hand (a
reviewer agent drafts them for russ to skim); a small extractor prints one
pinned section for a reviewer; TotW stubs carry `strength: guidance`.
`repo_shape` fails on: a rule file without front matter, a `mechanized:`
naming no real check, a `source:` anchor missing from the pinned copy, a
stub without an audience after a re-pin, a rule in no index, a stale
generated index.

Slices:

1. Local rule files plus generated indexes: the mechanical split of
   `docs/style.md` and the other rule docs into files, link rewrites. On
   Gemini after Thursday's reset, Claude review.
2. The Google stub generator, the extractor and the section tags.
3. The reviewer agents and `AGENTS.md` pointed at their generated indexes.

Owner: not yet assigned. Dependencies: 25.58.

*Test:* each `repo_shape` failure above has a fixture that fails first.

As built (25.61a, slice 1 for `docs/style.md` only; the other rule docs
keep their rules in place):

- Layout: one file per rule, `docs/rules/style/<name>.md` (168 files), and
  the hand-kept section template `docs/rules/style/_sections.md` (headings,
  section introductions, Appendix A, and one `<!-- rules: KEY -->` slot per
  section). Front matter: `id` (`rule-<name>`), `kind`, `mechanized` (`none`
  or `//pkg:target`, `repo_shape:<check>`, `style_matcher:<name>`),
  `audience`, `strength`, and for the generator `section` (a slot key),
  `order`, `layout` (`block` or `bullet`) and `title`. `source` waits for
  slice 2. All 168 are `kind: local` except `google-is-law` (`law`) and
  `prefer-consteval` (`overrides`).
- Of the 168, 116 are the old `<a id>` markers and 52 are text with no
  marker that was not a clause of the rule above it. Audience and
  `mechanized` were assigned from the section and from the checks each
  rule's own text names; russ should skim them.
- `docs/style.md` is the generated authors' guide, the whole text in
  section order (so the section numbers that code comments, agents and the
  review ledger cite stay valid). `tools/rules_gen.py`, run as
  `bazel run //tools:rules_gen -- --write`, also writes
  `docs/rules/authors-guide.md` (links by section),
  `docs/rules/reviewer-<audience>.md` (non-mechanized rules only) and
  `docs/rules/mechanized.md`. The five `index-*.md` stay hand-kept, with
  their lines linking the rule files.
- `mechanized:` is set only where the listed checks cover the whole rule;
  a check on one clause (80 columns of a language rule) is not listed, or
  the rule would drop out of the reviewer indexes.
- `repo_shape`: `rule_front_matter`, `rule_mechanized`, `rule_in_no_index`
  (a topic index must link the rule file; the generated guides do not
  count) and `rule_indexes_stale`, each with a fixture that fails first.
  The 52 rules with no index line before the split have one now, grouped at
  the end of `index-style.md`, `index-code.md` and `index-tests.md`. A rule
  file
  is read through the guide page built from it by `long_lines` and
  `split_code_spans`, so the allowlists keep their counts.
- Not rewritten: `docs/plan/review-findings.tsv` and the raw model outputs
  under `docs/plan/notes/model-trial-2026-10-21/`.
- The rest of slice 1 moves the rules of `AGENTS.md` (10 markers),
  `docs/design.md` (25), `docs/licenses.md` (1), `docs/plan/process.md` (62)
  and `docs/plan/orchestrator.md` (5) into `docs/rules/<topic>/`, with a
  `GUIDES` entry and a section template each, and turns the five topic
  indexes into generated ones.

As built (25.61b, slice 2, 2026-10-23): `//tools:google_stubs` writes one stub
per section of the pinned Google C++ (113), Python (75) and Shell (44) guides
under `docs/rules/google/` (232 files, a title and the pinned link, no copied
text; `kind: law`, `source:` the section's anchor), and `google_stubs --check`
with `google_stubs_current_test` keeps them current. The extractor prints one
pinned section: `bazel run //tools:google_stubs -- <guide>#<anchor>`. repo_shape
refuses a `source:` anchor missing from the pinned copy and a stub with no
audience. The audience table `docs/rules/google/audience.tsv` is a draft for
russ to skim (219 sections `author, style-review`, 83 of them also
`correctness`, 13 background sections `author` with `strength: guidance`). Left
out: the Markdown guide (no section anchors) and the Abseil Tips of the Week
(Apache-2.0 per the pin's README; they need their own reader and 83 audience
rows). Upstream's Python anchor `s3.17-main` names "3.16.5 Mathematical
Notation"; the stub keeps the anchor and a title-derived name.

As built (25.61d, the rest of slice 1): the marked rules of `AGENTS.md` (9),
`docs/design.md` (25), `docs/licenses.md` (1), `docs/plan/process.md` (62)
and `docs/plan/orchestrator.md` (5) are 102 rule files under
`docs/rules/<topic>/`, topics `agents`, `design`, `licenses`, `process` and
`orchestrator`: one topic per document, because a topic is one template
(`_sections.md`) and one generated page (`GUIDES`). Each document is now
generated from its template, with one `<!-- rules: NAME -->` slot where each
rule stood, and reads as before. The regenerated page equals the old text with
the markers removed (a marker alone on its line is joined to the line after
it, so a bullet that began `- <marker>` and a line break begins `- text`), the
links to the rules rewritten to the rule files, and, in `process.md`, a few
lines re-wrapped where those links made them long; the text is otherwise
byte for byte the old one. `AGENTS.md` is generated too: every agent
still reads all of it, and the cost is its first line, the generated-file
comment.
- What a rule file holds: a bullet or paragraph that carried the marker is the
  rule (a bullet is a `bullet` file; a numbered step with its nested text, a
  paragraph or a section is a `block` one). Where the marker sat on a heading
  (18 in `docs/design.md`, 4 in `process.md`), the heading stays in the
  template and the rule is the text of the section under it, up to the next
  heading of the same or a higher level or the next rule, because an index
  line links the file for the reasoning. A rule inside another's text is cut
  out of it and the rest of the outer text stays in the template.
- Audience: `orchestrator` is new; the rules of `process.md` and
  `orchestrator.md` are `orchestrator`, and the 22 every agent follows
  (the Bazel and KVM rules, the report and stop-on-denial rules, and so on)
  are `author, orchestrator`, so they are in the authors' guide; the nine
  `AGENTS.md` rules are `author`.
  The design rules are `author, correctness`, with `protocol` for those whose
  old index was `index-protocol.md`. `mechanized` is `none` for all 102. russ
  should skim these, as the audience tags of 25.61a.
- The five topic indexes are generated: each rule file has `index`,
  `index_order`, and `index_text` (the lead of a line) or `index_with` (a rule
  that joins the line of its lead), `index_label` and `index_note` only where
  the old link text or note was not the derived one. The text, dates and
  quotes are the old lines' words. The preamble is a template,
  `docs/rules/_index-NAME.md`; the one line that names no rule (Docker is
  production) is in that template, at the end of the process index instead of
  its middle.
- `repo_shape`: `rule_index` reports a marker left in a document and checks
  that `AGENTS.md` links each index; `rule_anchor_links` reports a link to
  `doc.md#rule-NAME` anywhere (recorded model outputs aside), so none can
  dangle. `docs/plan/review-findings.tsv` and the model outputs are as they
  were.
- Deviations: each document's commit also rewrites the links to its rules,
  since the anchors are gone with the markers and `repo_shape` would fail
  between commits otherwise. The text of `rule-index` and `rules-homed-once`
  and the reading table in `AGENTS.md` changed (a marker is not how a rule is
  added now); that is the one place the moved text is not word for word.

## 25.62 Files that change only by russ's ruling (russ, 2026-10-19; done)

Status, checked 2026-12-28: done 2026-10-23 (83ed6d874).

russ approved 2026-10-19: "ok", to the orchestrator's proposal, after he
asked "should we also have a separate check for the introduction of new
macros at all, to force authors to come to you with a request to be added to
the allowlist?"

1. A `process.md` rule, with anchor and index line, listing the russ-gated
   files, starting with `tools/approved_macros.txt` (created by 25.58).
   Candidates to add: the coverage baseline (`dcfs/coverage_baseline.txt`,
   which may only rise) and any exception lists russ owns.
2. A merge gate in the orchestrator's merge flow (a tool like
   `test_first_tool`, C++ preferred): it fails a branch whose diff touches a
   russ-gated file unless the merge record cites russ's approval with its
   date and quote; the orchestrator then asks russ before merging. Not
   CODEOWNERS (there are no pull requests).

Owner: not yet assigned. Dependencies: 25.58.

*Test:* a diff touching a gated file without a cited approval fails; with
one, it passes (fails first, with no gate).

## 25.57 The door moves to `backing::`; one `Syscalls` interface (russ, 2026-10-19; done)

Status, checked 2026-12-28: done 2026-10-23 (8a4a5c940); the door itself went
2026-12-17 (4be1e8205).

Supersedes 25.55 (folded into it). Source: the 25.53 review's question about
`read_own`, which russ answered with a redesign. His words (2026-10-19):
"The root of the problem is that we've added too many features to what are
supposed to be "thin" syscall wrappers ... the with-door syscalls are no
longer thin wrappers (so aren't exempt from our normal naming rules), and the
"door-free" ones are the real syscalls:: wrappers. You'll also need to update
our enforcement that backing calls go through the new with-door syscalls."
Then: "These with-door functions are also now "higher-level" ... So they can go
in the same file and namespace as backing::ReadFile". On the planned
`BackingSyscalls` interface: "For the BackingSyscalls interface we had
planned, why did we need that again? Why not just RealSyscalls and one or
more fake syscalls implementations for tests?" He confirmed the plan with
"Confirmed".

1. The door-guarded wrappers move up into `dcfs/backing.h` (namespace
   `dcfs::backing`) as CamelCase functions: `backing::Read`,
   `backing::Openat`, `backing::Fstatat`, and so on. Each is
   `RETURN_IF_ERROR(BackingDoor())` and then the thin call.
2. Until 25.41, the thin wrappers in `dcfs/syscalls.h` keep the man-page
   names (`syscalls::read`, ...), which 25.41 keeps as the lower-case
   members of `Syscalls` (russ, 2026-10-19: "Let's make the Syscalls
   interface use the man page naming convention."); today's
   `syscalls::read_own` becomes `syscalls::read`.
   `//dcfs:syscalls_backing`'s thin layer goes away, and with it the second
   set of by-name wrappers. The layering (russ,
   2026-10-19; 25.41 then folds the thin layer into `RealSyscalls`, see the
   [log entry](/docs/plan/log.md), "the thin layer is `RealSyscalls`") is:

   ```
   backing::ReadFile(ctx, ...)
     -> backing::Read(ctx, ...)         door check, then:
     -> ctx.syscalls().read(...)        the seam: RealSyscalls or a test fake
     -> RealSyscalls::read(...)         the thin layer: one libc call
     -> ::read
   ```

   The `backing::` door functions call `ctx.syscalls()`. The two middle
   arrows arrive with 25.41; until then `backing::Read` calls
   `syscalls::read(fd, buf)` directly, which 25.41 renames to the
   `ctx.syscalls()` call.
3. The enforcement is retargeted. `backing_door_guard.query` checks the
   `backing::` CamelCase functions, the poisoned-door test
   (`EveryWrapperRefusesOnceTheDoorIsPoisoned`) walks them, and a new check
   forbids the backing layers (`backing.cc` and its lower layers, the users
   now in `dcfs/syscalls_backing_users.txt`) from calling a thin
   `syscalls::` function that has a `backing::` twin. Its allowlist is
   shrink-only and names the call sites on dcfs's own fds: the lock file, the
   subprocess pipe, `startup_channel` and procfs (the 25.55 sites).
4. The call-site renames are mechanical: Gemini does them after its reset
   (the `dcfs-foreman` skill), Claude reviews.
5. `docs/style.md` 1.5, 1.6's door paragraph and 1.8 describe the old layering;
   this step carries their edits.

Placed in M0 before 25.41 (`README.md`, Queue item 2f). Owner: not yet
assigned (dcfs-implementer; dcfs-protocol reviews the door's enforcement).
Dependencies: 25.53 merged; 25.41 follows it.

As built (25.57a, items 1, 2, 3 and 5, 2026-10-23): the door functions are
a separate library, `//dcfs:backing_syscalls` (`dcfs/backing_syscalls.h`),
in namespace `dcfs::backing` beside `backing::ReadFile`, not in `backing.h`:
`//dcfs:backing` depends on `file_handle` and `device_id`, which call the
door functions, so `backing.h` would make a cycle. The `thin_syscall_twin`
check refuses a thin `syscalls::` call that has a `backing::` twin outside
the two layers; its shrink-only list `tools/thin_syscall_twin_sites.txt`
names the calls on dcfs's own descriptors. `startup_channel`'s `ReadReport`
moved from the door read to the thin `syscalls::read` on purpose (a pipe is
dcfs's own descriptor; a 25.55 site). Item 4's renames remain.

*Test:* the retargeted guard query fails on a `backing::` function without
the door guard; the poisoned-door test refuses every `backing::` function;
the new check fails on a backing-layer call of a thin function with a twin and
passes with the allowlist; the existing suites pass unchanged.

**docs/style.md to update when this lands**

- 1.1, `rule-mechanize-rules` (about line 139): the wording about the
  golden test of `syscalls_backing.h`'s dependents.
- 1.5 (about line 533): "named for its manpage in lower case"; "Anything else
  is a helper in `backing.cc` built on the plain wrappers"; "Nothing that is
  not a wrapper lives in `dcfs::syscalls`"; the "Why three libraries" sentence
  saying `syscalls_backing.h` is its own target; the `syscalls_process.h`
  description.
- 1.6, "Decision, no Backing class" (about line 672): "the one door ..."
  (`syscalls_backing`, enforced by the build graph).
- 1.6, the door paragraph (about lines 936 to 966): "every backing syscall is
  made by a wrapper of `syscalls_backing.h`, whose dependents ..."; "dcfs's own
  files ... use `syscalls.h`'s by-path calls"; "every wrapper then refuses";
  the sentences naming `backing_door_guard.query` and
  `SyscallsBackingTest.EveryWrapperRefusesOnceTheDoorIsPoisoned`.
- 1.8 (about lines 1262 to 1272): "the backing-reaching wrappers are
  `//dcfs:syscalls_backing` ..."; "`//tools:syscalls_backing_users_test`
  compares ..."; "That is why the wrappers are three libraries".
- `rule-no-raw-syscalls` (about line 599): "Syscalls go through
  `dcfs/syscalls.h` and `dcfs/syscalls_backing.h`"; "outside `dcfs/syscalls.cc`,
  `dcfs/syscalls_backing.cc` and `dcfs/syscalls_process.cc`".
- The `docs/rules/index-*.md` lines for those rules, where their wording
  names the old layering.
- `rule-function-names`: already updated on 2026-10-19, ahead of this step;
  nothing to do.

## 25.66 Build all C++ with -fno-exceptions (russ, 2026-10-20; done)

Status, checked 2026-12-28: done 2026-11-04 (55cac9421).

russ, 2026-10-20: "I want to disable exceptions in C++. There's a compiler
flag for it." Queued after the Claude reset of Fri 2026-10-23 (clerk batch
55).

Google's guide already bans exceptions ("We do not use C++ exceptions";
`docs/style.md` cites it, `rule-google-is-law`). The flag makes the compiler
enforce the ban, per `rule-authoritative-model`. Facts at queue time: no
`-fno-exceptions` anywhere in the tree, and no `try`, `catch` or `throw` in
`dcfs/`, `bench/`, `test/qemu/` or `tools/` `.cc` and `.h` files.

Scope:
- (a) Set the flag once for the whole build: a toolchain feature or a
  `.bazelrc` copt, the step picks which per `rule-survey-and-name-mechanism`.
  No target can opt out silently. Add a check that it holds.
- (b) Third-party C++ (absl, googletest with `GTEST_HAS_EXCEPTIONS=0`, and
  the others) builds with it.
- (c) Audit our calls to throwing std APIs: `at()`, `stoi`/`stol`, the
  `std::filesystem` overloads without an `error_code`, throwing `new`,
  `std::function`'s `bad_function_call`, `optional::value`, variant `get`.
  Under `-fno-exceptions` each of those failure paths aborts, against
  `rule-no-intentional-crashes`, so replace them with non-throwing forms
  (`from_chars`, `error_code` overloads, checked access). Test first where
  behaviour changes.
- (d) `docs/style.md`: a short rule that names the flag and cites Google,
  with its index line. The step writes that rule; the clerk does not.

Owner: not yet assigned. Dependencies: none.

## 25.67 Hooks enforce process rules (russ approved 2026-10-20; done)

Status, checked 2026-12-28: done 2026-10-23 (405570a87).

russ approved 2026-10-20: "Yes I agree. Also adopt the other ideas ... and as
you said, schedule the literature review." A rule that only lives in prose
is missed; a hook refuses the command before it runs. Survey Claude Code's
hook features first (`rule-survey-and-name-mechanism`, process.md), and the
brief names the mechanism and why the alternatives do not fit.

Scope: a pre-tool-use hook on Bash refuses these, and each refusal message
cites its rule anchor and gives the fix:
- (a) `pkill -f` and `pgrep -f` whose pattern matches their own command line
  (`rule-no-pkill-self`); the fix is an anchored pattern or a kill by PID.
- (b) a Bazel command run from the main checkout by a lane agent
  (`rule-cd-into-lane`); the fix is a `cd` into the lane.
- (c) `bazel run` with `--config=fast` (the step adds a rule anchor in
  process.md if no existing rule names it).
- (d) `git reset --hard` on a dirty tree (the step adds a rule anchor in
  process.md if no existing rule names it).

Not refused: polling loops (russ, 2026-10-20: polling is banned only in
checked-in code; `rule-no-polling-loops` now says so). Not refused: Docker
without `sg docker` (russ, 2026-10-20: "`sg docker` is no longer necessary
anywhere.").

Test first: each hook has a test with one refused and one allowed command
per case; the refused cases fail on the current tree (no hook yet).

Owner: not yet assigned. Dependencies: 25.63, 25.64.

## 25.68 Errors are remediation prompts (russ approved 2026-10-20; done)

Status, checked 2026-12-28: done: 25.68a 2026-10-20 (1764c63f), 25.68b
2026-10-23 (1ff95faa2).

russ approved 2026-10-20: "Yes I agree. Also adopt the other ideas ...".
Every error from `repo_shape`, `style_matchers`, `approved_macros`,
`commit_subjects.sh` and the clang-tidy wrapper states the rule, links its
anchor and gives a one-line fix. A meta-test asserts that each error message
carries an anchor. Mostly mechanical.

Test first: the meta-test fails on the current messages that lack an anchor,
then each message is fixed.

Owner: dcfs-mechanical (Haiku). Dependencies: 25.27.

25.68a (the `repo_shape` slice) merged to main 2026-10-20 as 1764c63f
(squashed from 2622ffe2 and f8a21e00; test_first_tool ACCEPTED; tools tier
green). The rest of 25.68 (the `style_matchers`, `approved_macros`,
`commit_subjects.sh` and clang-tidy wrapper messages) is still open, as is
25.68b (rule anchors, below).

## 25.68b Anchors for the checks that enforce no rule (orchestrator, 2026-10-20)

Queued (clerk batch 57). Follow-up to 25.68a. `tools/repo_shape_self_check_test.py` holds the set
`UNRULED` of seven checks whose messages give a fix and no rule anchor. This
step gives each a rule and an anchor, points the messages at them, and
empties and deletes `UNRULED`, so the meta-test requires an anchor for every
check. Mechanical, with two rule texts to write. Owner not yet assigned.
Dependencies: 25.68a (merged).

1. Anchors for rules already written but unmarked:
   - `fixed_arrays`: the FixedArray bullet in `docs/style.md` 1.2 (about line
     503) gets `<a id="rule-fixed-arrays"></a>`, with an index line in
     `docs/rules/index-style.md`.
   - `rule_index`: the AGENTS.md paragraph that says every ratified rule has
     one line (russ, 2026-10-18) gets an anchor, with an index line.
   - `agent_file_attributions`: a rule is homed once, so the anchor goes on
     the rule's home, not on the agent files that restate it.
   - `spdx_licenses`: `docs/licenses.md`, step 7.8, gets an anchor, with an
     index line.
   - Anchor names are suggestions; the step may choose others, but each
     check's message must link the anchor that exists.
2. Write the rule each of two existing checks enforces, citing the step
   that added it (26.13, commit 218891b8, for both):
   - `guest_scripts_used`: every guest script under `test/qemu/guest/` is
     used by a test in `test/qemu/BUILD.bazel`, or is a named helper (the
     exception list in `tools/repo_shape.py`'s docstring), or is sourced by
     another guest script.
   - `disabled_checks_listed`: every `disabled NAME ...` check of the guest
     scripts is named in `README.md`'s Limitations section.
3. The 80-column rule, option A (the style reviewer's option, decided by the
   orchestrator 2026-10-20; this replaces a general 80-column anchor): add
   to `rule-bazel-style` the sentence "BUILD, .bzl and .bazelrc lines are
   wrapped at 80 columns (repo_shape long_lines; buildifier does not wrap
   them)." Move "80 columns" from the shell preamble (`docs/style.md`, about
   line 1975) into the `rule-host-scripts-bash` and
   `rule-guest-scripts-busybox-sh` bullets. The `long_lines` fallback to
   `rule-bazel-style` then states the limit.
4. The Dcfs-prefix rule: `docs/style.md` line 617 ("a name ... never repeats
   the namespace") gets `<a id="rule-name-never-repeats-namespace"></a>`,
   with an index line. `project_prefix` cites it; 25.68a parked that check
   in `UNRULED` rather than keep a wrong anchor.
5. Messages point at the new anchors. Then `UNRULED` is emptied and deleted,
   and the meta-test asserts an anchor in every message.

*Test:* the meta-test fails while any check is in `UNRULED` or any message
lacks an anchor, and passes once each check's message links a marker that
exists in the docs.

## 25.69 Scheduled cleanup agents after quota resets (russ approved 2026-10-20)

russ approved 2026-10-20: "Yes I agree. Also adopt the other ideas ...".
Three cleanup agents run just after each weekly quota reset, each reporting
to the orchestrator:
- (a) doc gardening: `docs/design.md`, `docs/testing.md` and the READMEs
  against the code;
- (b) unenforced-rule finder: rules in the `docs/rules/` indexes with no
  check, each with a proposed enforcement;
- (c) stale plan entries.

The step decides the mechanism (in-session cron, a hook or a script) by
survey, as `rule-survey-and-name-mechanism` requires.

Test first: a seeded stale doc line, a seeded unenforced rule and a seeded
stale plan entry each produce a report line naming them.

Owner: dcfs-implementer. Dependencies: 25.27.

## 25.70 Harness measurements, generated (russ approved 2026-10-20; done)

Status, checked 2026-12-28: done 2026-10-23 (7ca6555ad).

russ approved 2026-10-20: "Yes I agree. Also adopt the other ideas ...".
A generated report (a tool under `tools/`, not hand-written) from
`docs/plan/review-findings.tsv` and `docs/plan/dispatch-ledger.tsv` gives:
- the first-review acceptance rate and rounds per step, by agent type,
  model, brief shape and slice size;
- findings by category over time;
- tokens per merged line.

Briefs are tuned from the report.

Test first: a fixture ledger and findings file with known counts make the
tool print the known rates (fails first, with no tool).

Owner: dcfs-implementer. Dependencies: 25.27.

## 25.71 Harness literature survey (russ approved 2026-10-20; Thu 2026-10-22)

russ approved 2026-10-20: "... and as you said, schedule the literature
review." Survey harness engineering for coding agents in industry and
academia: OpenAI harness engineering, Anthropic long-running harnesses,
SWE-agent's agent-computer interface, Agentless, sampling with test
selection, and others.

Run on Gemini Flash via `foreman --single --read-only`, Thu 2026-10-22 after
20:07 PDT (an in-session cron is set for 20:23). Output to
`docs/plan/notes/harness-survey-2026-10-22.md`, with recommendations against
dcfs's current practice. Log it in `docs/plan/log.md`.

Owner: the orchestrator, through the `dcfs-foreman` skill. Dependencies: none.

Done 2026-10-23: the survey ran on Gemini Flash after the 20:07 PDT reset
(27c8208f, wrapped 228fda63, fact-checked 5e38268f; note
docs/plan/notes/harness-survey-2026-10-22.md); its recommendations were
decided as 25.107 and 25.108, the orchestrator deciding on
2026-10-24.

## 25.72 Magic numbers: named constants with their source (russ, 2026-10-20)

Status, checked 2026-12-28: in progress. The check is on since 2026-10-23
(eec199ba6), and `tools/style_checks_allow.txt` still has 8 rows of it: five of
`dcfs/dir_cache_fs_listing_test.cc` and `dcfs/dir_cache_fs_sweep_test.cc`, which
wait for 22.7's change of those tests, and three whose lines need more than a
name. The proof `mount_path`
plants its faults in the text of `UnescapeMountinfoPath`
(`dcfs/mounts_below.cc`), and rewritten as a loop the function fails it: clang
compares with `samesign`, and crux-llvm calls that undefined. No test covers
the changed lines of `RunUmount` (`dcfs/umount_helper.cc`) and of
`tools/banned_symbols_fixture.cc`.

russ, 2026-10-20: "turn on
cppcoreguidelines-avoid-magic-numbers with the smaller list (0, 1, and 2)".
Turn on `cppcoreguidelines-avoid-magic-numbers` (or its alias
`readability-magic-numbers`; one of the two) with `IgnoredIntegerValues`
0;1;2 and no other default ignores.

0. Part 0 counts the findings per directory and reports them before any
   conversion.
1. Each literal becomes a named constant with a comment that cites where its
   value comes from (`docs/style.md` `rule-numbers-cite-their-source`).
2. Mechanical batches to `dcfs-mechanical` (Haiku), in slices of about 800
   changed lines.

Owner: not yet assigned (`dcfs-mechanical` for the batches). Dependencies:
none stated at queue time.

*Test:* a fixture with a bare literal is reported by the check, and the same
code with a named constant is not (fails first, before the check is on).

## 25.73 clang-tidy check inventory (russ, 2026-10-20; done in part)

Status, checked 2026-12-28: the inventory done 2026-10-24 (9d0768417,
a9991222a); the matcher for tests with no assertion is queued.

russ, 2026-10-20: "do an inventory of all clang-tidy checks and turn them on
if appropriate for our project".

Inventory every clang-tidy check in the pinned clang-tidy 22.1.8 and enable
each one appropriate for dcfs, with a reason recorded for each one left off.
Output a table in `docs/plan/notes/`, plus `.clang-tidy` changes in slices.

Owner: not yet assigned. Dependencies: none stated at queue time.

*Test:* the table lists every check in the pinned binary, each with either
enabled or a reason; a check missing from the table fails the step.

Amendment (russ, 2026-10-24: "Agreed to LLVM IR similarity, and
assertion-free matchers."; clerk batch 64): also include a clang-query matcher
that flags any googletest `TEST`, `TEST_F` or `TEST_P` with no `EXPECT_*` or
`ASSERT_*` (or project assertion macro) in its body. *Test:* fixtures: a test
with no assertion is flagged; a test with an `EXPECT_EQ`, and one with a
project assertion macro, is not (each fails first).

## 25.74 `ReadLinkAt` without the `PATH_MAX*4` cap (russ, 2026-10-20; done)

Status, checked 2026-12-28: done 2026-10-23 (bb0f6a103).

Fix `dcfs/backing.cc` `ReadLinkAt` (about lines 106 to 126). Drop the doubling
loop and its unexplained `PATH_MAX*4` cap, added in 1.2 (308dcb7a) and
unreachable on a real kernel by 4.14's own commit message. Follow
`readlink(2)`'s documented example instead: size the buffer from the symlink's
size plus one, make one call, and report a full buffer as the target having
changed. `/proc` magic links report size 0 and need a cited fallback.

Kernel facts at queue time: `symlink(2)` creation is limited to `PATH_MAX`
including the NUL, but reading has no `PATH_MAX` cap (`readlink_copy`,
`fs/namei.c:6402`). Filesystems bound it instead: ext4 at its block size, FUSE
at `folio_size-1` (`fs/fuse/dir.c:1831`). Delete the link-time fake of 4.14's
commit if nothing needs it.

Test first, on the current code: a target longer than the old cap is read
whole, and a full buffer is reported as a changed target. Owner: not yet
assigned. Dependencies: none; 25.75's first case re-measures the longest target
per filesystem on the tested kernel.

## 25.75 Kernel-facts probes for every bound the code branches on

M0 tooling (russ, 2026-10-20: "OK to doing 1-3").
`test/qemu/kernel_facts.cc` measures each bound or result the code branches
on, on the tested kernel, per supported backing (ext4, xfs, btrfs, tmpfs, FUSE).
Each value is pinned, and the code cites the fact. First case: the longest
symlink target per filesystem, for 25.74.

Owner: not yet assigned. Dependencies: 25.74 (its fact is the first case).

*Test:* a probe that reads a known fixture value fails before the probe exists,
and the pinned value fails when the measured value differs.

## 25.76 Fake manifest for wrapped syscalls and fakes

M0 tooling (russ, 2026-10-20: "OK to doing 1-3"). Every link-time wrapped
syscall (`-Wl,--wrap`, found by `bazel query`) and every `__wrap_` function
(found from the AST) has a manifest entry. The entry lists each result the
fake injects and where the real kernel produces it: a man-page ERRORS entry,
a kernel source line, or a kernel_facts test. Kernel source and kernel facts
are allowed because man pages omit real errnos (Rubio-Gonzalez and
Liblit, "Expect the Unexpected", 2010).

A check fails on an unlisted fake, and on an injected errno that none of the
three sources supports.

Owner: not yet assigned. Dependencies: 25.75.

*Test:* a fixture fake with an unlisted errno fails the check; a listed errno
with a valid source passes (each fails first).

## 25.77 Coverage of code only fakes reach

M0 tooling (russ, 2026-10-20: "OK to doing 1-3"). Bazel-tag the tests that
fake the kernel or backing (e.g. `fakes-kernel`).
Compare coverage from all tests with coverage from tests against the real kernel
and backing, using llvm-cov's per-test reports. Every line or branch covered
only by faked tests must cite its real cause through 25.76's manifest, or be
deleted. A check fails on any unexplained one. This would have flagged
`ReadLinkAt`'s `PATH_MAX*4` branch.

Order: 25.77 first of the M0 tooling steps, after 25.72 to 25.74 and before
25.75. Owner: not yet assigned. Dependencies: 25.72 to 25.74 (queue order).

*Test:* a line covered only by a faked test with no cause fails the check; the
same line with a manifest cause passes (each fails first).

## 25.78 Constant-mutant survivors must be explained

M0 tooling (russ agreed to the idea, 2026-10-20). The weekly C++ mutation
job, and `mutation-changed` for the constants a push touches, fail on a
surviving constant mutant with no `tools/mutation` `equivalent.txt` entry.
The entry names the file and the constant, and its reason points to the
constant's own comment. Flag entries whose constant is gone.

Owner: not yet assigned. Dependencies: 25.76 and 25.77 first (order in the
README queue).

*Test:* a surviving constant mutant without an entry fails the job; with an
entry whose reason cites the constant's comment, it passes; an entry naming a
removed constant is flagged (each fails first).

## 25.79 Kernel analysis tools: a comparison spike

Q; owner dcfs-investigator (russ, 2026-10-20: "OK").
Survey merged `1442c9d0` in `3ec7ca8a..3f1350dc`; remaining
experiments are open, not a gate that blocks 24.2.
Dead-code finding needs the kernel's real behaviour. Compare kernel analysis
tools for finding code that is dead given that behaviour. Candidates: Smatch
(static, return-value database); LKL plus KLEE (the kernel as a userspace
library, so syscalls are function calls and the analysis crosses the boundary
in one program); UML (in-tree `ARCH=um`, likely a harness rather than an
analyzer, since its syscalls are still trapped); S2E (whole-system selective
symbolic execution; check its maintenance and 6.12 support).

Benchmark questions, from the `PATH_MAX*4` case:
- Q1: the longest result `readlinkat` can return, on ext4 and on FUSE.
- Q2: the errnos `readlinkat` can return.

Judge each tool on: whether it runs on our pinned 6.12 source and config;
whether its answer is a proof (static over-approximation) or a witness
(symbolic under-approximation); the effort to make it hermetic under Bazel; and
maintenance.

Before any test: Smatch for Q2, to check 25.76's fake manifests mechanically;
LKL plus KLEE for Q1; UML and S2E only far enough to confirm or rule them out.

Output: `docs/plan/notes/kernel-analysis-spike.md`, with a recommendation and a
follow-up step if one tool earns it.

### Part 2: fit the test infrastructure

russ, 2026-10-20: "Yes, widen the spike". The output note
covers both parts.

(a) UML. Run a slice of the guest suite under `ARCH=um` at the pinned 6.12.
Measure its speed against QEMU with KVM and against QEMU with TCG. List the
fidelity gaps: block devices, dm-log-writes, power cuts, and virtio-scsi versus
ubd. Check whether time-travel mode (virtual time) removes timing flakiness.
Note how easy KASAN, gcov and gdb on the kernel become.

(b) LKL. Check MMU and page-cache fidelity (historically no MMU; check the
current state) for the page-cache, mmap, writeback and passthrough paths.
Measure kernel-facts probes in-process (mount an image, measure a limit) as a
fast path for 25.75. Note filesystem-image fuzzing (Janus-style). Sketch what an
`LklSyscalls` backend behind the 25.41 `ctx.syscalls()` seam would cost, for
single-process protocol tests with sanitizers, coverage and symbolic execution
spanning dcfs, FUSE and the backing. Any change to where tests run goes to
russ, since it touches `docs/style.md` `rule-tests-in-qemu`.

### LKL rebase measurement

russ, 2026-10-20: "UML being in the mainline tree is a significant positive
over LKL ... although LKL does let static analyzers cross the syscall
boundary."

Fact at queue time: `lkl/linux` master is based on v6.12.0 (Makefile 6.12.0;
last push 2026-09-28). The pinned test kernel is Alpine v3.22's 6.12.y LTS,
with the patch level floating (e.g. 6.12.113), so LKL lacks about a hundred
stable releases. UML builds from the exact pinned source.

Try applying LKL's diff against v6.12 (`arch/lkl`, `tools/lkl` and the rest)
onto the pinned 6.12.y source. Report whether it applies and builds, and the
conflicts and their cost. If it works, LKL analysis runs on the same kernel as
the tests. If not, evaluate the split: UML for tests on the exact kernel, LKL
for analysis, with results confirmed on the real kernel through kernel_facts
(25.75).

Owner: dcfs-investigator. Dependencies: 25.75 to 25.78 (queue order).

### Part 3: deterministic whole-system simulation that includes the kernel

russ, 2026-10-21: "Yes, agreed with your recommendation."
The output note covers all three parts.

Simulating through the 25.41 `Syscalls` seam alone covers only dcfs. The
kernel's FUSE side is a fake there, so gaps in our FUSE model carry over
unseen. Part 3 asks for a deterministic simulation that runs the real kernel
side too. Candidates:

(a) QEMU `-icount` with record/replay (rr). TCG only, one vCPU. Check replay
support for virtio-scsi and for block devices. The strongest option for
replaying a failing run.
(b) UML time-travel: the `inf-cpu` mode and `ext` with an external
controller, on the exact pinned source.
(c) LKL with our own `host_ops` for threads, semaphores and timers: full
control of scheduling and time in one process. Caveats: the 6.12.0 base and
page-cache behaviour (see the LKL rebase measurement above).

Measure each candidate on: whether it runs our guest workloads; whether it is
deterministic across reruns; whether it can explore schedules; and how fast it
is.

Baselines: code-only simulation through the 25.41 seam, and GenMC on small
concurrent units such as the dirty set.

Owner: dcfs-investigator. Dependencies: 25.41 for the seam baseline; the
rest of the spike is independent.

## 25.80 Typed FDs in `dcfs/backing.cc` (russ, 2026-10-20; done, M0)

Status, checked 2026-12-28: done 2026-10-23 (f7f67a546) and 2026-10-24
(825b66964, no raw descriptor outside the files that hold it).

russ, 2026-10-20: "dcfs/backing.cc uses ints for FDs. Use FileDescriptor. We
need to mechanically prevent this."

Placed in M0 right before 25.41, after the Fri 2026-10-23 reset (`README.md`
M0 row). Mechanical batches go to Haiku, in slices of about 800 lines.

Facts at queue time: about 54 `int fd` and `int dirfd` style parameters in
`dcfs/backing.cc`, fed by `FileDescriptor::operator*` (`*fd`) at call sites.
`dcfs/fd.h` exposes the raw int through `operator*` and `Release()` to anyone.

(a) Ownership in the signatures. `backing.cc` functions take
`const FileDescriptor&` to borrow, and `FileDescriptor` by value to take
ownership. This pulls 25.38 items 2 (`DirFd` distinct from `FileDescriptor`
for the `*at` calls) and 7 (calls that return a new descriptor return
`FileDescriptor`) forward for `backing.cc`. 25.38 says so.

(b) Prevention by the type system (`rule-types-over-comments`; the compiler is
the authoritative model). `FileDescriptor::operator*` and `Release()` take a
passkey that only `Syscalls` and `RealSyscalls` (and any listed libc-boundary
adapter, for example a socket received from systemd) can construct. Outside
those, no code can get an int fd, so int-fd parameters have nothing to
receive. Where a non-dcfs API hands us an int fd, the adapter wraps it at once.

(c) A clang-query matcher as the second check: no call of
`FileDescriptor::operator*` or `Release` outside the passkey holders, with
fixtures.

(d) Tests stay unweakened. Fakes construct `FileDescriptor`s the 25.41 way.

Coordinate with 25.41: `FileDescriptor` is bound to the `Syscalls` that made
it, so the passkey is the same one.

Owner: dcfs-implementer for the type and matcher; Haiku for the mechanical
slices. Dependencies: 25.57; 25.41 follows it.

As built (25.80a, part (a) for `dcfs/backing.cc`, 2026-10-23): borrowed
descriptors are `const FileDescriptor &` (optional ones
`absl::optional_ref<const FileDescriptor>`), owned ones by value, and new
ones are returned as `FileDescriptor`. `DirFd` (25.38 item 2) moves to
part (b): no door takes one yet, so it lands with the door signatures.
Raw ints remain at the doors (`backing_syscalls.h`), `FileHandle::FromFd`
and `FromDirEntry`, `GetDeviceId`, the `ProcFdPath` format, and the
`MountFds` ints that `StillWritable` takes: part (b)'s inventory, with
the `int` borrows outside `backing.cc` that `rule-ownership` lists.

As built (25.80b, parts (b) and (c) and `DirFd`, 2026-10-24): the doors
(`backing_syscalls.h`) and the thin calls under them, `fcntl`, `poll`, `send`,
`mmap`, `inotify_add_watch`, `dup`, `flock` and `dup2` take a
`const FileDescriptor &`; the `*at` calls take a `DirFd`. `poll` of several
takes `PollEntry` (a descriptor and its events), not `struct pollfd`.
`FileHandle::FromFd` and `FromDirEntry`, `GetDeviceId`, `ProcFdPath`,
`MountFds::Get` and `Fds` (pointers to the descriptors it owns),
`StillWritable`, `InstanceLock::Probe`, `Await`, `Holder` and `LockDevice`, the
umount helper's cache descriptor, `ReadAll`, `FuseRequest::PassthroughOpen` and
the testonly observers take descriptors too; `docs/rules/style/ownership.md` no
longer lists exceptions. `FileDescriptor::operator*` and `Release` take an
`FdKey`, which only `FdAccess` (`dcfs/fd_raw.h`) can make. The matcher
`tools/style_matchers/raw_fd_access.query` reports a call of either, or of
`FdAccess`, of `syscalls::call_with_fd`, or of the testonly number helpers
(`DescriptorNumber`, `ReleaseDescriptor`, `LowestFreeDescriptor`; today's
callers are exempt by name), outside the holders (the syscall layer,
`fd_test.cc`, the FUSE request and `testonly/files.h`), and
`dcfs/fd_raw_users.txt` (a genquery golden, `//tools:fd_raw_users_test`) pins
who may depend on `fd_raw.h`.

Design decisions of 25.80b: (1) `DirFd` can hold the current directory
(`DirFd::Cwd()`), which 25.38 item 2 says it cannot: about 350 call sites in
tests, bench and tools pass `AT_FDCWD` with a path, so an unrepresentable
`AT_FDCWD` needs path doors (`Open`, `Mkdir`, `Stat` ...) first; the one
spelling is greppable, and 25.38 deletes it. The alternative, doors for paths in
this slice, was a second interface of about 40 functions. (2) The passkey is a
class with a private constructor and one friend, `FdAccess`, in a header with no
dependencies, so that the syscall libraries include it without a cycle (fd.h and
syscalls.cc are one library). Until `Syscalls`/`RealSyscalls` exist (25.41) its
holders are those libraries, the FUSE request (libfuse takes an int) and the
testonly helpers; 25.41 replaces the friend with `RealSyscalls` and moves
`FdAccess`'s functions into it; until then they are public (a friend can name an
already-declared namespace-scope function, but the holders' some 60 signatures
and the include cycle stand in the way), and the matcher and the golden are what
keep others out, a deviation from (b)'s "only the holders can construct it"; so
code outside the holders can still reach an int through `FdAccess`, and `fcntl`
refuses `F_DUPFD`. Bazel visibility is per package, so the golden, not
visibility, names the holders. (3) A number a libc hook or a library owns is a
`BorrowedFd` (never closes it); a descriptor for the life of the process is
`Leak`ed, not released as an int. (4) Fakes: the constructor is
`FileDescriptor(FdKey, int)`, made through `FdAccess::Wrap` by the holders
(after the review: wrapping a number a library owns would double-close it;
`BorrowedFd(int)` stays public), the `__wrap_` hooks wrap their argument in a
`BorrowedFd`, and a test that needs a number (the target of `dup2`, a limit just
above the next descriptor, a session's custom io) calls
`testonly::DescriptorNumber`, `LowestFreeDescriptor` or `ReleaseDescriptor`,
which are in `testonly/files.h`, a holder. (5) `dup2`'s `newfd` and
`pidfd_getfd`'s `targetfd` stay ints: they are numbers in a table
(`STDOUT_FILENO`, another process's), not descriptors held.

## 25.81 A test lives next to the code it tests (russ, 2026-10-21; queued, M0)

russ, 2026-10-21: "The rule should be that foo_test lives next to foo."
Approved "Yes please".

Placed in M0 after the Fri 2026-10-23 reset and after 25.79 (`README.md` M0
row).

Cause: `tools/waitexit.c` and `test/qemu/waitexit_test.cc` both arrived in
88b30933 (25.33b, 2026-10-17). No rule said where a test lives, and the agent
took "runs in QEMU" to mean "goes in `test/qemu/`". A file-name scan on
2026-10-21 found this is the only case.

(a) The rule, in `docs/style.md` section 2, anchor `rule-test-beside-code`,
with a line in `docs/rules/index-tests.md`: `foo_test` lives in the same
directory and Bazel package as `foo`. `test/qemu/` holds only end-to-end
tests. Running in a guest does not change where a test lives, since
`qemu_cc_test` loads from any package.

(b) A check built on the build graph (`rule-authoritative-model`): for each
test target `N_test`, `bazel query` whether it depends directly on a target
`N` in another package, and fail if so. The message gives the fix ("move it to
`<package>/N_test`") and the anchor (25.68 direction). Fixtures: a misplaced
test fails, a co-located one passes, and an end-to-end test with no
same-named library is ignored.

(c) Move `test/qemu/waitexit_test.cc` to `tools/waitexit_test.cc`, with its
BUILD target and its `--wrap` linkopts, keeping the test unchanged. It fakes
`pidfd_open` and `poll`, so 25.76 and 25.77 cover it.

Test first: the check fails on the current tree before the move. Haiku can do
(c).

Owner: dcfs-implementer for (a) and (b); Haiku for (c).

## 25.82 `repo_shape` checks untracked files (clerk batch 61; done, M0)

Status, checked 2026-12-28: done 2026-10-23 (2669c40f4).

Clerk batch 61, 2026-10-21.

Cause: `tools/repo_shape.py` takes its file list from `git ls-files` (its
two call sites, one for the checks and one for the self-check), so a new
file is unchecked until it is committed. A new file that breaks a rule passes
until then. Found when `1e78c266` broke the check (pending notes,
2026-10-21).

(a) Check the index plus untracked files that are not ignored:
`git ls-files -co --exclude-standard`. A rule violation in a new file then
fails at once, before commit. Test first: a fixture with an untracked file
that breaks a rule fails, and an ignored file is still skipped.
(b) If Bazel's sandbox cannot see untracked files, document the gap in
`docs/testing.md` and the commit checklist instead, and say so in the report.

Owner: dcfs-implementer. Queued after 25.81 in M0 (`README.md`, item 12a).

## 25.83 test_first judges Starlark tests (done)

Status, checked 2026-12-28: S1 done 2026-10-22 (04da34e0a), S2 and S3 2026-10-23
(402e6acb8, 205e1581f). The tool was deleted 2026-12-14 (52fd8222b).

Source: 12.25's style review round 2, Q1, ruled by the orchestrator as
option (a) under russ's "brittle tools are not acceptable":
`test_first_tool` cannot judge a tests-only commit with Starlark tests
(file rule, package load failure at the first commit, owners limited to
cc/py/sh tests), so this step fixes the tool first, and 12.25 merges
after it.

Review rounds 1 and 2 (Haiku) were both fix first; the step failed review
twice, so it escalated from dcfs-implementer to dcfs-protocol (CLAUDE.md).
The escalated round (`43a83516`, `d56f2b85`) got the tool to ACCEPT
itself.

russ, 2026-10-21, re-split the step into slices: S1, Starlark test files
and owners (the H1 ruling: a Starlark slice is credited only with a
failing test its own BUILD statements add; the orchestrator's ruling on
S1's review, 2026-10-22: H1 credits a target, not a case); S2, exit 3
tied to the package; S3, the unloaded-package review
rebuilt on buildozer (russ: "I do want the buildozer approach"). Paced on
Sonnet with Haiku reviews, Opus kept for 26.46 and 12.30 (orchestrator,
option (b)).

Done 2026-10-22 (04da34e0). S1, Starlark test files, owners, whole-name
match, merged; the follow-up slice S1b holds S1's two known limits, after
2026-11-07 (25.89). 12.25 waits for S3.

## 25.84 Downloader config (russ, 2026-10-21; done 2026-10-22)

Source: 25.83's escalated round found libpfm's only BCR mirror
(`netcologne.dl.sourceforge.net`) does not resolve here, so every `//...`
query exit-3'd, and asked russ to commit a `--downloader_config` rewrite
so other machines and CI can fetch it.

russ, 2026-10-21: approved, and asked why the orchestrator asked at all:
a ratified principle settled it.

Done 2026-10-22 (4d42770d). `tools/bazel_downloader.cfg` rewrites
libpfm's dead sourceforge mirror to `downloads.sourceforge.net` and
`.bazelrc` enables it, so other machines and CI can fetch it; the
registry's integrity check still covers the libpfm archive.

## 25.85 Model chains per role (russ, 2026-10-21; done 2026-10-22)

russ, 2026-10-21: "I'd like in-repo to have the concept of model chains,
and we'll have an out-of-repo config file that defines my particular
chain."

Rulings (russ, 2026-10-22): Q1, free and local models lead a chain only
in roles the trial found them fit for (`rule-chain-free-local-fit` is
attributed to russ, 2026-10-22; the "pending russ" wording leaves
OPENCODE.md and its index line); the invalid-key mark of one hour is
confirmed, "although if there's a way to query the credit reset time, do
that instead" (the follow-up is 25.90).

Done 2026-10-22 (49b3b039). `tools/agents/model_chain.py` picks per role
from a chain file with availability state; russ's chain file is at
`~/.config/dcfs/model_chains.toml`.

## 25.86 No binary blobs (russ, 2026-10-21; done 2026-10-22)

russ, 2026-10-21: "no binary blobs in the repository without my
permission."

Done 2026-10-22 (33cf9212). `repo_shape`'s `approved_binaries` fails a
tracked binary not listed in `tools/approved_binaries.txt` (a row needs
path, approver and reason); the list starts empty. The one tracked
binary, the Alpine test apk, is replaced, not listed: `signature_test`
takes the apk that `@alpine_busybox` downloaded, through the new
`keep_apks` attribute.

## 25.87 foreman runs the Claude Code CLI (done 2026-10-22)

Source: russ's Claude Max subscription cannot be spent through the API
(handoff, 2026-10-22); foreman drives the `claude` CLI as a backend.

Rulings: Q1 (the orchestrator, 2026-10-22, under "Google style is law"):
Python is 4-space; the style
commit `33b30c74` converts `foreman.py` and `foreman_test.py` to
4-space. Q2 (russ, 2026-10-22): Bash stays allowed in Claude write jobs,
as in agy ("Yes. Keep it that way.").

The `haiku`-answered-by-`claude-sonnet-5-5` oddity did not reproduce: CLI
2.1.302, `claude -p --model haiku` stream-json gave init, `message.model`
and `modelUsage` all `claude-haiku-5-5` (2026-10-22).

Done 2026-10-22 (33b30c74 style, 7858437e). foreman runs the Claude Code
CLI as a backend, recording the answering model from `modelUsage`.

## 25.88 lanes inside the checkout (russ, 2026-10-21; done 2026-10-22)

russ, 2026-10-21: "I'd like the entire project to be contained within
~/Sources/dircachefs." This step is the prerequisite for moving the lanes
into `lanes/`: `.bazelignore` and `.gitignore` for `lanes`, and the
dashboard's path.

Done 2026-10-22 (52df5841). `lanes/` inside the checkout: path, ignores,
docs.

## 25.89 test_first's two known limits (25.83 S1b; done 2026-10-23)

25.83 S1's two known limits, queued as its follow-up slice after
2026-11-07 (pending note, 2026-10-22): an indented non-rule line after a
rule's closing `)` inside a top-level `for` or `if` block is taken as
part of that rule, and a hunk that mixes a comment change with a code
change counts as code.

Done 2026-10-23. Limit 1 was gone already: 25.83 S3 reads a statement's
lines from `buildozer print startline endline`, which ends a statement at
its own `)`, so `StatementEnd` (and the layout guess) no longer exists.
Real buildozer lists no statement of a `for` block and cannot print one
of an `if` block (no verdict), so the over-credit has no way in. Pinned
by a scripted `Check` test with the survey's block (the hunk on the line
after the `)` credits nothing) and by two `test_first_buildozer_test`
cases against the pinned binary. Limit 2: `Hunk` keeps the new-file line
of each added line of code (and `first` for each removed one) instead of
one flag, and `Touches` asks whether one of them lies in the statement;
real buildozer extents begin and end on code lines, so a mixed hunk
reaches it only if a statement ends on a comment, which the test scripts.
Two DeepSeek findings on 25.83 S1 closed with it: a Starlark slice's own
target that timed out, failed to build, had no status or was not run is
now refused by name (it was neither credited nor refused), and
`test_first_test` lists `@absl//absl/algorithm:container`.

Owner: foreman's worker, 2026-10-23.

## 25.90 model_chain from-error reads the reset time (25.85 follow-up; done)

Status, checked 2026-12-28: done 2026-10-23 (a2b9cd31a).

russ, 2026-10-22: "although if there's a way to query the credit reset
time, do that instead." After the grant resets: where an error carries a
reset time (Anthropic's `retry-after` or `anthropic-ratelimit-*-reset`
headers, if OpenCode passes them into the error text), `from-error` uses
it instead of the fixed hour. Replace the "russ's own words are not
recorded" comment in `model_chain.py`.

Owner: not yet assigned.

## 25.91 Agents load only what they need (russ, 2026-10-22; draft)

russ, 2026-10-22: "Give it to Yubaba and I'll review it." A subagent
starts at about 15,500 tokens, about 6,700 of them from the instruction
files, much of which serves only the orchestrator. A small local model
with a 32K context is coming, so every token a subagent does not need
should go.

Owner: not yet assigned.

## 25.92 Instruction files that do not depend on the harness (russ, 2026-10-22; draft)

russ, 2026-10-22: "Ideally it wouldn't be Claude specific." AGENTS.md
holds every rule every agent needs, and CLAUDE.md becomes an import of
it plus one line for the orchestrator; the rules about the maintainer's
own machine move to a gitignored AGENTS.local.md, which Claude Code
loads through a one-line CLAUDE.local.md and OpenCode through its
instructions list.

Owner: not yet assigned.

## 25.93 foreman: claude orchestrator mode, compaction (russ, 2026-10-22)

russ, 2026-10-22: "Let's get foreman-claude in orchestrator mode built as
soon as quota frees up." foreman runs a claude session as the worker with
fix rounds that continue it, reviews on agy or on a one-shot plan-mode
claude (`--review-backend`), the quota guard and ledger rows for both
backends, and `/context` and `/compact` at the pause points
(`--compact-above`).

As built (2026-10-23): a claude review defaults to `haiku` (russ,
2026-10-23: "--review-model (default haiku)"). foreman takes the diff
itself, since plan mode with no permission prompts refuses a reviewer's
Bash call without a word, and sends the review prompt on stdin, so no
argument-size limit applies and the diff is never cut: `claude -p` with
no prompt argument reads stdin (headless docs, "Pipe data through
Claude"), which the CLI caps at 10 MB and fails past. The 64 KiB diff
limit of the first build was a guess at half of the kernel's
MAX_ARG_STRLEN and made the step's own 102 KB diff unreviewable, so it
is gone. The review fails, never NONE, on untracked files, on nothing to
review, on a nonzero exit and on a permission denial. Not done, from the
round-2 style review: the ledger-row grouping in `run_foreman`'s
`finish` (a refactor of its own); dropping the `after-worker`
`/context` check, and giving agy reviews the embedded diff, wait for
russ.

Owner: not yet assigned.

## 25.94 Mission Control, second design (russ, 2026-10-23)

russ, 2026-10-23: "Since moving away from Claude Code I don't have the
dashboard anymore. Can you make me a replacement? Maybe take a second
thought through its entire design"; and: "I'd like to see 'ops' stuff like
credit spend, what lanes are busy, etc., but also a 'product' view like
what's being worked on, what's upcoming, what landed recently, how far we
are from various milestones". The design, with the orchestrator's rulings
of 2026-10-23 appended, is
`docs/plan/notes/dashboard-design-2026-10-23.md`.

Two views, Ops and Product, on one static page and in `dashboard.py show`,
read from `~/.cache/dcfs-dashboard/state.json`, which `dashboard.py refresh`
writes. The old upload skill and the upload code in `dashboard_lanes.py`
stay; the OpenCode idle plugin is skipped. `docs/plan/questions.tsv` holds
the questions waiting on russ.

- 25.94a (slice A): the data side and the terminal view for both views:
  `tools/agents/dashboard.py`, its tests and fixtures, `pools.example.toml`,
  `questions.tsv`.
- 25.94b (slice B): the HTML page, the OpenCode-cost pools, the servers'
  busy state, ledger anomalies, chain warnings, foreman calling `refresh`.

Owner: dcfs-implementer (slice A: Claude through foreman).

## 25.95 foreman checks a step's history (orchestrator's proposal, 2026-10-23)

The orchestrator, 2026-10-23: in 25.83 S2, foreman's orchestrator mode ran a
worker, two Haiku review rounds and two fix rounds, yet the result could not
merge: the first commit mixed tests and code (no tests-only commit) and
three subjects were 84 to 110 columns. The review rounds judge code, not
history, so these surfaced only at the orchestrator's merge check and cost a
separate job.

In orchestrator mode, on both backends, after the worker's turn and after
each fix round, foreman itself runs in the lane
`bash .github/ci/commit_subjects.sh BASE..HEAD` and
`bazel run //tools:test_first_tool -- --first=FIRST --last=HEAD` (FIRST is
the first commit above BASE). A failure is treated like a review finding: its
output goes into the next fix round with the review's findings, and the run
does not end clean while either fails. `summary.md` records both verdicts.
`--no-history-check` turns it off for jobs that are not plan steps; single
and read-only runs never check. Documented in `tools/agents/README.md` and
the `dcfs-foreman` skill; the unit tests use a fake for both commands.

Owner: dcfs-implementer (Claude through foreman).

## 25.97 site_edit: one-site edits on a small model (orchestrator, 2026-10-23)

A driver that feeds one-site mechanical edits to a small local model. The
orchestrator, 2026-10-23: russ's local server totoro (Qwen 3.5 9B) scored like
the strongest models on one-site mechanical edits in the trial (include blocks
byte-identical to the key, API rewrites token-equal) but loops on open-ended
prompts. It is free and slow, so it should do mechanical batches one site at a
time, with the build and the tests as the check and a stronger model looking
over the batch. It serves 25.72 (magic numbers) first.

`tools/agents/site_edit.py`, documented in `tools/agents/README.md`:

- `sites` lists the sites of a rule from clang-tidy's report (25.72:
  `cppcoreguidelines-avoid-magic-numbers`, `IgnoredIntegerValues` 0;1;2), with
  the enclosing function from clang-query's `function` matcher; no regex over
  C++.
- `prompt SITE` prints a closed-book prompt; `apply SITE ANSWER` validates a
  unified diff of that function only and applies it, or rejects it with a
  reason and changes nothing.
- `run --model M --limit N` loops over sites with
  `opencode run --agent closed-book` from `/tmp/opencode/cli`, 10 minutes per
  site (a host-tool timeout, 1.11), and records each outcome in a JSONL ledger
  under `~/.cache/dcfs/site-edit/`; a timeout or a rejection skips the site.
- `verify` builds and tests the packages of the changed files; the
  orchestrator runs it.

Owner: dcfs-implementer (Claude through foreman).

*Test:* `//tools/agents:site_edit_test`, with fakes for clang-tidy output and
the model (fails first: the library does not exist).

## 25.101 the dashboard names its steps (russ, 2026-10-23)

russ, 2026-10-23: "The item numbers (like 25.63) on the dashboard's
product view mean nothing to me. I need a key or something that tells me
what they are." And "waiting on russ" listed branches that only the
orchestrator merges: russ reviews nothing by rule (he asked the
orchestrator to approve its own work, 2026-10-23).

1. Everywhere a step number appears (Next, the milestone lists, Landed,
   Being worked on, the Ops lanes and foremen, cost per step) the text
   view and the page show it with its title: the plan heading without the
   trailing parenthesis, cut at a word to about 60 characters with an
   ellipsis. A slice uses its parent's title plus the slice; a range or a
   group lists each member; a step with no heading shows
   `(no plan entry)`. On the page the full heading is the hover title.
2. Waiting on russ lists only the open rows of `questions.tsv` (which
   hold the permission denials and the money or account matters). A
   branch ahead of main with no worker shows under Lanes as
   `awaiting merge (orchestrator)`.

Owner: dcfs-implementer.

## 25.103 No `char *` outside the libc calls (russ, 2026-10-23; done in part)

Status, checked 2026-12-28: the matcher is on since 2026-10-24 (6a06fd74e). The
sweep is not finished: `tools/style_checks_allow.txt` has 65 rows of
`char_pointer_string`.

russ, 2026-10-23, on `backing_syscalls.h`: "Can we safely ban `char *` for
strings everywhere besides the entry/exit points of dircachefs? ... Mount
mixes char* and string_view kind of randomly." The rule "No `char *` for
strings" (docs/style.md 1.2) already holds outside the boundary files, but
the exemption is too wide. backing_syscalls.{h,cc} is no boundary: it
forwards to `syscalls::` (russ, 2026-10-23: "backing_syscalls.cc is *not*
an exit, it calls syscalls:: functions"), so it gets no exemption. The
exits are the libc calls inside the `syscalls*.cc` files (with
`sqlite.cc` and the `fuse_reply_*` sites); the `syscalls*.h` declarations
take approved types too. Narrow the `char_pointer_string` matcher's
exemption to those `.cc` files; fix every site it then flags, tests first:
a nullable libc string becomes `std::optional<std::string_view>` (mount(2)'s
`source` and `fstype`), an output byte buffer becomes `std::span<char>`
(`Readlinkat`, `Flistxattr`, `Listxattr` and their kin in `syscalls.h`).
Fit: a mechanical batch with a precise spec (agy, Gemini Flash).

Checked 2026-10-23 (foreman-2): the matcher does not exist. 25.24, which was
to add it, never ran (no `char_pointer_string.query` in
`tools/style_matchers/`; the rule file `no-char-pointer-strings.md` says
`mechanized: none`), so there is no exemption to narrow and 25.103 takes
25.24's work with the narrower boundary, in slices:

1. The matcher `char_pointer_string` under the style aspect, as 25.24 (1)
   describes it (a `char *` or `const char *` parameter, return type, field
   or local; good and bad fixtures, failing first), exempting only the
   `syscalls*.cc` files, `sqlite.cc`, `fuse_request.cc` and the libfuse
   callback signatures in `fuse_ops.cc`. Every site it finds elsewhere goes
   into `tools/style_checks_allow.txt`, which may only shrink, as each
   matcher's sites did when it was switched on (25.21), so the check is on
   from this slice.
2. Then the sweep, one file or one subsystem per slice, each emptying its
   rows of the list: `syscalls.h` and `backing_syscalls.{h,cc}` (the
   optional and span types above), `sqlite.h`, `fuse_request.h`,
   `fuse_ops.cc` past each callback's first line, `main.cc`'s argv, then the
   rest of `dcfs/` and `bench/`, as 25.24 (2) and (3) list them. A grep (a
   lead, not the matcher's count) finds about 90 `char *` lines in those
   files.

Slice 1 needs the matcher designed (Sonnet); the sweep slices fit agy.

## 25.98 meters from authoritative sources (russ, 2026-10-23)

russ, 2026-10-23: "settle fixed facts ahead of time, read varying facts at
the moment of use, and probe only what has no authoritative source", and
"read the docs before using a new thing" (`docs/style.md` 1.12,
`AGENTS.md` rule-read-the-docs). Two meters were guessed from something
near the fact; each has a source that states it.

1. Max's weekly use comes from the stream. The claude CLI's stream-json
   output emits `rate_limit_event`s (SDK reference, SDKRateLimitEvent,
   https://code.claude.com/docs/en/agent-sdk/typescript). foreman records
   the last reading of each window of each claude session as `rate_limit`
   in `tokens.json` and under `## rate limit` in `summary.md`, and the
   dashboard's Claude pools take the newest of those and the pty panel.
   `claude_usage.py` stays as the fallback and for the pre-run quota check,
   since no event exists before a request. The reference gives neither the
   units nor `unifiedWindows`; both come from the recorded streams (a
   fraction of the window; epoch seconds), as `tools/agents/README.md`
   says. Done.
2. The local servers' state from llama.cpp: the servers panel reads each
   server's `/props` and `/slots` (base URL and key file from `[[server]]`
   tables in `pools.toml`, the key sent as a bearer header and never
   printed) instead of guessing from OpenCode sessions; NVIDIA stays the
   OpenCode-session heuristic. Not started: the worker could not read
   llama.cpp's server documentation (the web fetch was denied), and the
   endpoints are not to be used before it has been read.

Owner: dcfs-implementer (Claude through foreman).

## 25.100 the dashboard finds its tools without PATH (russ, 2026-10-23)

russ runs `dashboard.py refresh` from a systemd user timer, whose PATH
(the user instance's, from `environment.d`) lacks `~/.npm-packages/bin`, so
every `opencode` call failed with "No such file or directory" and the
sessions, credit and servers panels showed errors. Shells and foreman runs
have `opencode` on PATH, so no test saw it.

`pools.toml` gains optional top-level keys `opencode`, `claude`, `agy`,
`git` and `python3`, each a program's path; a program not named is looked up
on PATH as before. A program that is not found is one `tools:` error, naming
what it was looked up as and the fix (`set opencode = "/path"` in
`pools.toml`, or put it on PATH), however many sections ran it.
`claude_usage.py` takes `--claude PATH` and names a claude it cannot find
before it forks, instead of timing out on a panel that never draws. Tests:
`//tools/agents:dashboard_test` (`ToolsTest`, including a refresh under
`PATH=/usr/bin:/bin` with the fake `opencode` given by path) and
`//tools/agents:claude_usage_test`.

Open, from the review (2026-10-23):
- With `refresh --read-meters` (the timer does not pass it), a claude that
  is not found is a `pools:` error quoting claude_usage's "claude not found
  (looked up as ...)", not a `tools:` line with the fix.
- `dashboard_lanes.py`'s own commands (the hooks, `quota`, `gh` for CI) still
  look their programs up on PATH; they do not run from `refresh`.

Owner: dcfs-implementer (Claude through foreman); finished by the
orchestrator after the worker's turn ended.

## 25.104 A setfsuid restore failure: tested (russ, 2026-10-23; done)

Status, checked 2026-12-28: done 2026-10-24 (6905708e0).

russ, 2026-10-23, asked whether a failed restore of root's credentials
should poison the cache's database too. No: the poisoned shutdown relies
on the database to keep the dirty set for the next start's recovery
(docs/design.md, "Caller credentials"), and the cache's files (the
database, `-wal`, `-shm`; `temp_store=MEMORY`) are opened as root at
startup, and the filesystem uid is checked only at path lookup, creation
and removal. Step 25.9b tests the poisoned shutdown, but only through a
failed `setgroups` (`PoisonedBackingTest` in `dcfs/dir_cache_fs_test.cc`),
after which the thread is back at fsuid 0. 25.15 made
`syscalls::setfsuid`/`setfsgid` read back and fail with `EPERM`, and
`RestoreRoot` poisons on that, but "the wrappers' EPERM branch has no
test" (25.15): a restore that leaves the thread at the caller's fsuid is
untested. (A first version of this entry was withdrawn on the false claim
that `setfsuid` reports no failure; russ: "We determined that setfsuid
_can_ fail though.")

Tests first, in QEMU: a fault seam for `syscalls::setfsuid` and
`setfsgid` like 25.9b's `SetgroupsFault` (an `--wrap` link of the mangled
name); with the restore's `setfsuid(0)` failing, the request fails with
`EIO`, the door is poisoned, the loop serves nothing more, the mutation's
parent stays dirty, the dirty mark is committed, `FinishRun` fails at the
door and the clean-shutdown flag stays unset; the cache's close (SQLite's
unlink of `-wal` and `-shm`, a path operation that may fail with `EACCES`
at the caller's fsuid) leaves a cache the next start opens, recovering
that dirty set. Same for `setfsgid(0)`. If a test fails, the fix is part
of this step, tests first; never a weaker test. Fit: dcfs-protocol
(crash and failure handling).

## 25.102 foreman: long commands in the foreground (orchestrator, 2026-10-23)

On 2026-10-23 three claude workers under foreman (25.98, 25.100 and 25.101)
started Bazel in the background and waited for its notification. A claude
turn ends at its `result`, when the model stops calling tools, so each turn
ended there, foreman stopped the run, and `summary.md` said only "claude
ended a turn without JOB-COMPLETE"; a sub-orchestrator finished the three
steps by hand.

1. Every claude message foreman sends carries
   `CLAUDE_FOREGROUND_INSTRUCTION` before the `JOB-COMPLETE` instruction: run
   long commands such as Bazel in the foreground and wait for them, and wait
   in the foreground for one the tool's timeout moved to the background.
2. `ClaudeSession.turn` keeps the last `background_tasks_changed` list of
   the stream. A turn that ends without `JOB-COMPLETE` while that list, at
   the turn's first `result`, still names a task fails with that cause and
   the tasks' descriptions, which `summary.md` reports under `## error`.

The event's shape is from the recorded streams and the CLI's help text: the
SDK reference could not be read (the web fetch was denied). Tests:
`//tools/agents:foreman_test`, with the fake CLI emitting events in the
recorded shape (fails first: no instruction, and the generic failure).

Owner: the orchestrator.

## 25.105 Every branch covered (russ, 2026-10-23; queued)

Q, open. Evening handoff: slice 1 is built on an unmerged branch
`e1de39c6..6fbcb30e`; deciding review and merge remain. Do not mark
the parent done: F16's subsystem-by-subsystem seed burn-down follows.
The coverage baseline is russ-gated and is not changed by this plan.

russ, 2026-10-23, after the `setfsuid` restore failure turned out
untested: "let's add a static analyzer of our code that requires all
branches have coverage." Today two checks exist: the gate
(`tools/coverage_gate.sh`) compares only the totals with
`dcfs/coverage_baseline.txt` (lines 97.27, branches 83.97), and 25.39a's
`tools/diff_coverage` requires every changed line and branch to be taken,
exempt rows in `docs/coverage.md`. Neither looks at old code: 25.15's
untested `EPERM` branch predates 25.39a and stays untaken unnoticed.

Extend `diff_coverage` (or a sibling check on the same lcov reading) to the
whole tree: every executable line and every branch (`BRDA`) of `dcfs/*.cc`
and `dcfs/*.h` must be taken, unless listed in `docs/coverage.md` with a
reason. A `.cc` no instrumented test links is named as a whole, as
25.39a's check does. The static half: the branches come from the source,
not only from what ran, so a file or function no test reaches counts too.
The existing untaken branches are seeded into a list that may only shrink
(like `tools/repo_shape_long_lines.txt`), each with its file and text;
burning it down is follow-up work, by subsystem. No exemption may cover a
branch that poisons a subsystem (`PoisonBacking()`, a status passed to
`PoisonIfNotRestored`, and the cache's poison once 25.28d lands): those
need a test, and the step's own first slice writes the missing ones,
together with 25.104's `setfsuid` and `setfsgid` faults. Read first how
clang's source-based coverage reports branches (the llvm-cov docs) and
which `BRDA` records Bazel's lcov holds for macro expansions
(`RETURN_IF_ERROR`, `ASSIGN_OR_RETURN`), and say in the step how
compiler-made branches are told apart from the code's; never exempt by
pattern without that reading.

*Test:* an untaken branch in a fixture lcov, unlisted, fails; listed with
a reason, passes; a listed branch now taken fails until its row is
removed (the list shrinks); an exemption of a poisoning branch fails (each
fails first). Fit: dcfs-implementer (tools), then dcfs-protocol for the
poison tests.

## 25.97b site_edit: a stronger model decides (sub-orchestrator, 2026-10-23)

Follow-up F17 (`docs/plan/followups/`). The magic-number prompt of 25.97
(`build_prompt` in `tools/agents/site_edit.py`, the TASK paragraph) asks the
small model to choose a constant's name ("named kLikeThis") and its source,
and offers `// Source unknown: ` when the function does not show one. totoro's
first batch copied both: constants named like the placeholder and comments
that cite nothing, which `rule-numbers-cite-their-source` calls a defect (the
batch was left uncommitted in lane-5, branch `feeder-totoro`, and is not to be
merged). Choosing a name and finding a source is judgement; totoro is good at
the one-site edit only (25.97). So the two are split:

1. **Decide.** A new command, `site_edit.py decide --limit N PATH...`, lists
   the sites as `sites` does and asks a decider, one site at a time, for a
   decision: the constant's name (Google style `kName`, saying what the value
   is) and the comment that cites its source as the rule allows (a kernel or
   man-page contract at its source, a measurement, or russ's ruling); or that
   the site needs no constant, with the reason; or that no source can be
   cited, with what is missing. The decider is the first available model of
   the `dcfs-reviewer` chain (`model_chain.py`, used as a library, not a
   copied list), run with `opencode run --agent ro-review` (reads the
   workspace, edits nothing) from `/tmp/opencode/cli`; an exhausted chain
   stops the command with `pick`'s message, never a weaker model. (A Max
   decider through the claude CLI waits on F8: the chain file cannot name a
   foreman backend yet.) The answer has a fixed format that the driver
   parses; one it cannot parse is recorded as `undecided` and the site is
   skipped. Each decision is appended to
   `~/.cache/dcfs/site-edit/RULE.decisions.jsonl`
   with the site's file, function, literal and the text of its line, which is
   how `run` finds it again after edits move the lines.
2. **Apply.** `run` asks the small model only about sites that have a
   decision with a name, and its prompt gives that name and comment verbatim:
   "replace the literal with NAME, declared `constexpr` just above the first
   statement that uses it, with exactly this comment above it". The prompt
   no longer says "kLikeThis" or "Source unknown". `apply` also rejects an
   answer whose added lines do not hold the given comment and a declaration
   of the given name, or that leave the literal at the site. A site whose
   decision is "no constant" or "no source" is never sent to the small model;
   both stay in the decisions ledger for the orchestrator to triage (an
   exemption needs a rule; a missing source needs a reader).
3. **PWD.** `run_model` starts `opencode` with `cwd` set but `PWD` inherited
   from the driver, so `opencode run`, which talks to a background service,
   resolves the caller's directory rather than `/tmp/opencode/cli` and its
   closed-book agent. The driver sets `PWD` to the directory it runs the model
   in, for the decider and the small model alike.

Documented in `tools/agents/README.md`, "site_edit". Owner: dcfs-implementer
(Claude through foreman).

*Test:* `//tools/agents:site_edit_test`, fakes for the decider, the small
model and the chain (each fails first): `decide` records a name, a no-constant
and a no-source decision, and an unparsable answer as `undecided`; an
exhausted chain stops it; `run` skips a site with no decision or a nameless
one; the small model's prompt holds the given name and comment and neither
"kLikeThis" nor "Source unknown"; `apply` rejects an answer missing the given
comment or name; the model command sees `PWD` equal to its working directory.

## 25.99 end-of-work checklists and a loop check (russ, 2026-10-23)

russ, 2026-10-23: "I like the idea of checklists that are done at the end of
work", with the worry that `docs/style.md` "is a massive document, so if we
don't do anything like that I'd be worried about limited attention". Done
first on branch `step-25.99` (before 25.61 moved every rule into a rule file),
then redone on the rule files; follow-ups F11 and F14 are part of it.

1. **Checklists**, one file per role under `docs/rules/`:
   `checklist-coder.md` (12 questions; before the report),
   `checklist-reviewer.md` (11; before the verdict) and
   `checklist-orchestrator.md` (13: six before a dispatch, six before a
   merge, one before a turn ends). Every question links to the rule file it
   checks (`/docs/rules/<topic>/NAME.md`, never an anchor) and restates none.
   The rules chosen are the ones `docs/plan/review-findings.tsv` records most
   (rows whose rule column names them, counted on 2026-10-23: comments 1.9: 91,
   Abseil 1.2: 44, reachable cause 1.10a: 29, tests 2: 27, docs and commits 7:
   26, behave like the backing or 1.12: 21) and the ones russ named: test
   first, read the docs, a fact assumed fixed is pinned by a test, no timers or
   retry loops, comments name their source, commit subjects and bodies, and
   for the orchestrator the merge procedure and the model-choice rule (fit
   first, then cost). The orchestrator's two last additions are the
   follow-ups: F11 (question 13: were the rows of `docs/plan/followups/`
   read, added and closed, and did every recommendation of a report get a
   decision: `docs/rules/orchestrator/followups-file.md`) and F14 (question 6:
   did every claim about the code, the tests or the plan cite what was read
   in that turn, and was the evidence against each proposed or withdrawn step,
   test or rule searched for and cited:
   `docs/rules/orchestrator/check-before-claiming.md`). They raise the
   orchestrator's list from 11 to 13, so the bound is 8 to 13 questions.
2. **The rule and its homes.** `rule-end-of-work-checklists` is the rule file
   `docs/rules/agents/end-of-work-checklists.md` (topic `agents`, so
   `AGENTS.md` carries it; `index-process.md` lists it through its front
   matter). The text of the loop check that the first version put in
   `docs/style.md` is the last bullet of `docs/rules/style/no-retry-loops.md`.
   The orchestrator notes' pointer to the checklist is in
   `docs/rules/orchestrator/_sections.md`; the statistics rule is orchestrator
   question 3, not repeated in the notes. A question names the rule's subject
   in one clause (coder question 3 is "Does your code keep to the rule against
   statistical methods on what can be known?"); the rule's exceptions, lists
   and thresholds stay in the rule file.
   `bazel run //tools:rules_gen -- --write` wrote `AGENTS.md`,
   `docs/style.md`, `docs/plan/orchestrator.md`, the authors' guide and
   `index-process.md`; none was edited by hand.
3. **Wiring.** foreman appends the lane's `docs/rules/checklist-reviewer.md`
   to its agy and claude review prompts, after the task and before the diff
   (a lane without the file fails the review, never `NONE`) and, after the
   checklist, "Answer only the questions the diff and the task let you
   answer; a question you cannot answer from them is not a finding. The
   reply format above wins over the checklist's." (a diff-only reviewer
   cannot run commands, so some questions are not its to answer), and tells a
   writing worker, in the first prompt and in each fix round, to run
   `docs/rules/checklist-coder.md` before its report
   (`tools/agents/README.md`, "foreman"). Each `.opencode/agents/*.md`
   (and, since 25.99c, `.claude/agents/*.md`) says when to run its
   checklist. `tools/repo_shape.py` has two checks:
   `checklists` (in `CHECKS`) checks that the three files exist, have 8 to 13
   questions, that each starts with Is, Does, Did, Do, Are, Was or Were (a
   no is the finding on every question), that every link of a question is a
   repo-absolute link to a rule file that exists, with no anchor, and that
   the orchestrator notes name the orchestrator's checklist; `checklist_briefs`
   (in `CHECKS` since step 25.99c) checks that every brief in
   `.claude/agents` and `.opencode/agents` names the checklist of its role
   (the reviewers' the reviewer checklist, any other the coder checklist).
   **The `.claude/agents/*.md` briefs.** Those files are protected, so this
   step did not edit them and `checklist_briefs` was not in `CHECKS` (it
   would have been red from the start). The maintainer added the text below
   to each file in step 25.99c (follow-up F20), which moved
   `checklist_briefs` into `CHECKS`. In
   `dcfs-implementer.md`, `dcfs-investigator.md`, `dcfs-mechanical.md` and
   `dcfs-protocol.md`, as a new paragraph after the one that begins "Before
   anything else, read `AGENTS.md`" and before the `docs/style.md` paragraph:

       Before you report, also run `docs/rules/checklist-coder.md` on your
       diff and commits (`docs/rules/agents/end-of-work-checklists.md`); fix
       what a no shows.

   In `dcfs-reviewer.md`, as a new paragraph after the one that ends "Run the
   reviewer checklist in `docs/abseil-utilities.md` section 3 on every diff."
   and before "Report findings ranked by severity":

       Before you give your verdict, run `docs/rules/checklist-reviewer.md` on
       the diff (`docs/rules/agents/end-of-work-checklists.md`); a no is a
       finding.

   In `dcfs-style-reviewer.md`, replace the paragraph "Run the reviewer
   checklist in `docs/abseil-utilities.md` section 3 on every diff." with:

       Run the reviewer checklist in `docs/abseil-utilities.md` section 3 on
       every diff, and before your verdict `docs/rules/checklist-reviewer.md`
       (`docs/rules/agents/end-of-work-checklists.md`); a no is a finding.

   Decision with its alternative: split `checklists` in two (the briefs part
   pending until 25.99c, the rest running at once); the alternative, the
   whole check pending, would have left the files, the question counts and
   the links unguarded for as long as the briefs were unedited.
4. **Loop check**, `repo_shape.py` `waiting_loops`: in Python (the `ast`),
   shell and C and C++ (scanned; the mechanism is named in
   `docs/rules/style/no-retry-loops.md`), a loop that sleeps or counts
   attempts is reported unless a comment in it or directly above it says
   `retry loop approved, russ, YYYY-MM-DD`, `unknowable: SOURCE` (a retry or
   backoff against something with no documentation or source) or, for a loop
   that sleeps and never for one that counts attempts, `cannot signal: WHAT`
   and what the interval bounds (the timeout `docs/rules/style/no-timers.md`
   permits where the thing waited for cannot signal). Prior art:
   the identifier ban proposed in 25.10 item 3 (`kAttempts` and friends in
   `dcfs/`) is a subset of this and is not built separately; `guest_sleeps`
   counts bare sleeps per file but does not see loops or retry budgets.
   Decision with its alternative: a sleep in a guest script that
   `tools/repo_shape_sleeps.txt` already counts is not reported again (the
   list is russ's ratified, shrinking inventory of those timers, plan step
   6.5 removes them); the alternative, annotating each with `unknowable:`,
   would be untrue (the kernel is knowable) and annotating with the approval
   would forge russ's words.
   The check is pending (`PENDING_CHECKS` in `repo_shape.py`): written,
   unit-tested and exercised by the error-message test, but not in `CHECKS`,
   because a gate that is red from the start is ignored. The self-check test
   fails when the real tree is clean, and the change that resolves the last
   site below moves it into `CHECKS`.
   Sites found when the check landed (eight, on 2026-10-23), and what became
   of each:
   - `tools/agents/gemini_watchdog.py` (poll): annotated `cannot signal:`, the
     reason `docs/rules/style/timers-host-tools.md` already gives (first
     written as `unknowable:`, which is for a retry against something with
     no documentation or source, and is not this case).
   - `dcfs/backing.cc` `ListXattrOPath` and `GetXattrOPath`, and
     `dcfs/dir_cache_fs.cc` unlink, rename and readdir (five `attempt`
     loops): russ ruled on 2026-10-10 that they go (25.10a and 25.10b), so
     no approval exists to quote and they are reported until those steps
     land.
   - `test/qemu/guest/xfstests.sh` (the syslog marker, up to 20 tries with a
     one-second `timeout`) and `tools/smoke_readonly.sh` (a manual script
     that polls for the mount): knowable events exist for both; a fix needs
     a guest or root run this step did not have, so they are reported until
     russ approves them in place or a step replaces the waits.
     What a replacement of the xfstests wait found, from the first version of
     this step (busybox 1.36.1, run on the host in a user and mount namespace
     with `syslogd -C` and `logread`; not run again for this version):
     `logread -f` replays nothing already logged, so a marker sent before it
     starts is never seen; started first and fed through a fifo, with the
     marker sent after, it sees the marker with no timer. What remains is
     that nothing says `logread -f` has attached, so a marker sent at once
     may be logged before it does; that race is what the 20 tries cover. A
     step must close it (an attach signal, or syslogd logging to a file the
     test reads) before the loop can go; it needs a guest run.
     The five `dcfs/` sites cannot be annotated with a true comment:
     `unknowable:` is for behaviour with no documentation and no source (the
     kernel has both), and the approval is russ's to give. The fix is 25.10a
     and 25.10b as ruled on 2026-10-10 (the model's retry-or-EAGAIN branch
     goes with 25.10a).
5. This entry.

*Test:* tests first, in a tests-only commit that fails on main:
`//tools:repo_shape_self_check_test` (the loop check on Python, shell and C++
fixtures with the comment forms that excuse a loop and those that do not; the
checklist counts and links; the briefs check; the pending-check guards; the
CLI) and `//tools/agents:foreman_test` (the reviewer checklist in the agy and
claude review prompts, a missing file failing the review, the coder
checklist in worker and fix prompts and not in a `--read-only` run). The
checklists' questions and the rule files are docs and change no behaviour; the
questions' wording is checked by review, their shape by `checklists`.

Owner: dcfs-implementer (Claude Sonnet 5.5).

## 25.97c site_edit: the deciding model edits (russ, 2026-10-24; done)

Status, checked 2026-12-28: done 2026-10-24 (64dee5617). The tool was deleted
2026-12-10 (2a6339689).

russ, 2026-10-24, on 25.97b's split (a stronger model decides each site,
totoro applies): the decision fully specifies the edit, so totoro saves
no tokens and adds a way to break the build; and "Agents have tools for
editing files." One agent per file, from the chain fit for it, gets the
file's sites (`site_edit.py sites`), decides each name and cited source,
and edits the file itself; the usual checks follow (build, the file's
tests in QEMU, the allow-list rows removed, a style review by a second
model before merge). Remove `decide`, `run` and the answer format from
`site_edit.py` and its README; keep `sites`. Measure first, on three
files, the decider's tokens and findings per site against per file, and
batch by what wins. Then 25.72's burn-down of the magic numbers listed in
`tools/style_checks_allow.txt` runs this way, a file per merge.

As built: slice 1 (64dee561) left `site_edit.py` with only `sites`. The
measurement (`docs/plan/notes/site-decider-2026-10-24.md`) chose per file:
about four times cheaper per site than per site, and consistent within a file.
Each burn-down merge is one file: a Sonnet worker decides every site of the
file, edits it, removes the file's magic-number rows from the allowlist, runs
the file's tests, and a style reviewer of another model checks each name and
source before the merge. russ's hold on large-scale refactors until 25.147
does not cover it: each site is a judgement, not one rule applied everywhere
(the orchestrator, 2026-10-24).

## 25.106 Totoro screens citations against comments (russ, 2026-10-24)

russ, 2026-10-24, asked for small but useful work for totoro (the local
9B model: fit for closed, single questions, not for open prompts). Many
comments cite a source (a kernel file and line at a pinned version, a man
page, a spec section); 25.45's checker shows the cited line exists, not
that it says what the comment claims. A script pairs each comment's claim
with the cited lines; totoro answers `supports`, `does not` or
`cannot tell`, one citation per prompt, closed-book; every answer other than
`supports` goes to a stronger model (the reviewer chain) to confirm, and
confirmed ones become findings for a fix step. Measure before use: score
the screen on known cases (citations already found wrong or right in
`docs/plan/review-findings.tsv`, and seeded mismatches) for findings
caught and false alarms; it runs on the tree only if the numbers are
recorded in the step and judged worth it. Later candidates, same shape,
if this one earns its keep: tests whose assertions do not check what their
name says (test-gap is the largest finding category), and comments that
say what instead of why.

Amended 2026-10-24 (the routing survey's recommendation 8, adopted; F52):
memoize the screen's per-citation answers by exact content hash (SHA-256
over the prompt template's version, the cited source's bytes and the
claim sentence), so a second round re-verifies only the citations the new
diff touched; exact match only — no semantic cache, which would guess
about code.

## 25.107 Survivors in a step's code answered before merge (russ, 2026-10-24)

Q, open. 25.39b carries the reusable Bazel mutation target; this step
carries the pre-merge procedure and evidence. Share one result and
survivor list; do not build or count a second mutation gate.

From the 25.71 survey's first recommendation (adopted; decisions in
`docs/plan/notes/harness-survey-2026-10-22.md` section 5): test gaps are
the largest finding category. The `mutation-changed` job mutates only the
protocol functions of `tools/mutation/scope.txt`, and its survivors are
findings, not failures (russ, 2026-10-08), read by nobody in particular.
Keep CI as ruled; change the merge procedure: before a step merges, run
`tools/mutation/mutate.py changed` on its range, with the scope widened to
every function the step changes, and each survivor gets a test that kills
it or an `equivalent.txt` entry with its reason; the merge record names
the run. Measure the cost on three recent steps first (mutants, minutes)
and bound it as the CI job does. *Test:* the merge check fails on a step
with an unanswered survivor and passes once it is killed or listed (each
fails first). Fit: dcfs-implementer (tools).

## 25.108 Long foreman sessions compact (russ, 2026-10-24)

H, merged `01564b5f..f5cd4c31` (foreman-2's evening handoff).

From the 25.71 survey's second recommendation (adopted). foreman refuses
`--compact-above` with `--single` (`tools/agents/foreman.py`, the argument
checks), and every long-running foreman and feeder runs `--single`, so a
session rereads its whole transcript each turn (one foreman run read
about 43 million input tokens). Make compaction work for `--single`
claude sessions at their pause points, with a default threshold, and say
in the README how the threshold was chosen. Read Claude Code's docs on
compaction and auto-compaction first. *Test:* a `--single` run past the
threshold sends `/compact` at its next pause point; below it, none (each
fails first). Fit: dcfs-implementer (tools).

As built (01564b5f, f5cd4c31): a `--single` run has one user turn and so no
pause point, so instead of a `/compact` it gives the CLI `--autocompact` with
the window of `DEFAULT_COMPACT_ABOVE` (20 percent of the 1M window: 200k,
Claude Code's idle-compaction default, checked against recorded runs);
orchestrator-mode runs compact at their pause points as before, now by
default. Whether the flag takes effect in `claude -p` mode is documented for
the CLI only and not yet observed; `tools/agents/README.md` "Compaction" says
what would show it. The deviation from the *Test:* line above is the
orchestrator's decision (2026-10-24): the alternative was a timer.

## 25.109 Follow-up triggers fire on their own (russ, 2026-10-24)

The 25.71 fact-check merged and follow-up F1 (its trigger) went unnoticed
until russ asked: no one watches triggers, and the orchestrator hears of
a foreman's merge only by looking. russ, 2026-10-24: "Agreed to do your
recommendations for missing triggers."
1. `docs/plan/followups/` triggers become machine-checkable where they
   can: `merged:STEP` (a commit on main whose subject starts with the
   step), `closed:ID` (another row done), `date:YYYY-MM-DD`; free text
   stays allowed for the rest. A tool (`tools/agents/followups.py fired`)
   lists open rows whose trigger has fired; `repo_shape` checks the file's
   shape (six fields, unique ids, a known trigger form or free text).
2. The dashboard shows the fired rows first, by owner.
3. When a row owned by `orchestrator` fires and was not fired before, the
   existing refresh timer wakes the orchestrator once, naming the rows: no
   wakeup when nothing fired. The wakeup is
   `~/.config/dcfs/wake-orchestrator.sh "MESSAGE"` (25.123's
   `wake_orchestrator.py`, which reads which orchestrator is current from
   its switch file), never `opencode run --session` directly, so the target
   stays in that one place and switching the orchestrator between Claude
   Code and OpenCode (F38) changes only the switch file (the main
   orchestrator, 2026-10-24).
4. A foreman's merge commit names the follow-up rows it satisfies, and
   foremen close them in the same change.
Read the rules on timers and retry loops first and say in the step how
item 3 complies. *Test:* a fixture file and history where `merged:25.71`
has fired lists that row and only it; a second run does not wake again
(each fails first). Fit: dcfs-implementer (tools).

## 25.110 Read the Go meter (russ, 2026-10-24)

russ, 2026-10-24, asked for the OpenCode Go usage the console shows (a
graph, and bars for the rolling, weekly and monthly limits). An Argon
investigation (the OpenCode repository files and the live reads of
2026-10-24 that `tools/agents/opencode_go.py` cites in its comments:
anomalyco/opencode, packages/core/src/credential.ts and
packages/core/src/plugin/provider/opencode.ts) found
`GET https://opencode.ai/console/api/go/status`, authenticated as the
OpenCode CLI is (the `opencode` credential in
`~/.local/share/opencode/opencode.db`, read-only; bearer token and
`x-org-id`): `access.meters.{fiveHour,week,month}`, each with
`usedMicroCents`, `limitMicroCents` and `resetsAt`. Go's inference
responses carry no usage or rate-limit headers, even on 429. The meter
varies, so it is read at the moment of use (rule: fixed facts once,
varying facts when used): `dashboard.py` shows the three bars for the Go
pool, and `model_chain.py pick` skips a Go entry whose window is used up,
naming the window and its reset, instead of learning it from "Go usage
limit exceeded". The endpoint is undocumented: the reader fails loudly on
a changed shape and falls back to today's behaviour; a test pins the
shape from a recorded response (no token in it). Never print or log the
token. *Test:* a recorded response at 100% of the week makes `pick` skip
Go with its reset time; below, it picks Go (each fails first). The
useBalance exception (a Go entry used past a used-up window when the
account balance pays) was dropped: orchestrator, 2026-10-24, no evidence
that the balance pays past a used-up window. Fit: dcfs-implementer (tools).

## 25.111 Quota percent per merged step (cloud session, 2026-10-24)

From the cloud session "dircachefs credit spend optimization", working for
russ on his goal of more merged steps per percent of weekly quota (clerk
batch 64).

Extend `tools/agents/harness_report.py` (25.70; today it reports tokens per
merged line) with the percent of each pool's weekly quota spent per merged
step: Claude Max, agy (Gemini) and Go. The inputs are the ledger
(`dashboard_lanes.py ledger by-parent`) and the quota readings. Chart it
weekly on the dashboard,
so that changes to briefs and slicing can be scored before and after.
Generated, not hand-written.

Owner: not yet assigned. Dependencies: 25.70. *Test:* test first. A fixture
ledger and fixture quota readings give a known percent per merged step; the
report does not compute it before the change (fails first).

## 25.112 Slices stay small mechanically (cloud session, 2026-10-24)

From the same cloud session (clerk batch 64). Slices stay small by
mechanism, not by discipline: foreman watches a worker's context size and
elapsed time. Past a threshold, it has the worker commit what builds and
starts the rest as a new slice in a fresh agent with a short brief. The
thresholds come from the ledger, the shape of 17.2e and 22.5: one agent
growing to hundreds of thousands of tokens, and 25.80b, which ran 6 hours
with 85 uncommitted files. Each threshold cites its source
(`rule-numbers-cite-their-source`).

Owner: not yet assigned. Dependencies: none stated at queue time. *Test:*
test first. A fixture worker below the threshold keeps running; one above it
is stopped at a commit and resumed as a new slice (each fails first).

Amended 2026-10-24 (the routing survey's recommendation 3, adopted; F52):
the same mechanism truncates tool output deterministically where it is
produced and masks observations in long worker sessions — a passing target
answers in one summary line, a failing one keeps its failing block.
Failure lines are never truncated: an observation mask that hides a
failure signal makes the agent repeat failed approaches (the
trajectory-elongation the survey cites, Lindenbauer et al.). Mask at the
moment an observation is produced or at a slice boundary, never by
rewriting an earlier turn, so the prefix cache survives.

## 25.113 Standard-library hardening in test builds (russ, 2026-10-24)

russ, 2026-10-24: "Also agreed to add standard-library hardening in test
builds" (clerk batch 64). Enable the pinned standard library's assertion mode
for every test configuration, not production: libstdc++ `_GLIBCXX_ASSERTIONS`,
or libc++ hardening, whichever we link. Fix what it finds, test first. Show
one deliberately out-of-range access failing under the test configuration.

Owner: not yet assigned. Dependencies: none stated at queue time. *Test:* a
deliberately out-of-range access in a test fails in the test configuration,
and the report shows it failing before the fixes.

## 25.114 Lifetime annotations (russ, 2026-10-24)

russ, 2026-10-24: "also adding lifetime annotations" (clerk batch 64).
`[[clang::lifetimebound]]` on functions returning views (`std::span`,
`std::string_view`, references into members), clang's dangling warnings as
errors, and clang-tidy `bugprone-dangling-handle` configured for our view
types. A matcher or check that a function returning a view of a parameter or
member carries the annotation, with fixtures.

Owner: not yet assigned. Dependencies: none stated at queue time. *Test:* a
fixture function returning a view of a parameter without the annotation is
reported; with it, it is not (each fails first).

## 25.115 Catalogue of helpers, so agents reuse code (russ, 2026-10-24)

russ, 2026-10-24: "let's generate a catalogue of helpers. I guess the
embedding can help to do the selection of helpers to put in a coding agent's
context? Remember we're trying to save on tokens too!" (clerk batch 64).

(a) Generate it deterministically from the headers with the clang AST
(`rule-authoritative-model`): each public function, type and macro of
`dcfs/`, `dcfs/testonly/` and `tools/`, with its signature, the first
sentence of its comment, and its header and Bazel target. It is a Bazel
target, and a test fails if the checked-in copy, if any, is stale.
(b) Search before write: a command such as
`bazel run //tools:helpers -- search "TEXT"` that agents run on demand,
cheaper in tokens than putting the
catalogue in every brief. The author brief and the coder checklist require a
search before adding any new helper.
(c) Selection for briefs, kept small for tokens: deterministic first, the
helpers in the Bazel deps (`bazel query`) of the targets the step touches;
then, if F40 shows embeddings win on prose-to-code retrieval, rank those by
similarity to the step text and inject only the top few within a token
budget.
(d) Measure it with 25.111: tokens per dispatch and duplicate or
reinvented-helper findings, before and after.

Amended 2026-10-24 (the routing survey's recommendation 5, adopted; F52):
briefs also carry an AST skeleton of each touched file (signatures, bodies
elided) and the symbol slices around the step's targets, as Agentless does
— about 2.3x-3.6x cheaper per issue than SWE-agent on SWE-bench Lite (the
survey's fact-check corrected the draft's 4x-8x). The worker keeps the
Read tool for full bodies when a skeleton is not enough.

Owner: not yet assigned. Dependencies: 25.27a for (a) and (b); 25.111 for
(d); F40 for (c). *Test:* a fixture header's function appears in the
catalogue with its signature and target, and a stale checked-in copy fails
the test (each fails first).

As built (2026-12-28), `//tools/helpers`
([README](/tools/helpers/README.md)):

- (a) An aspect over each package's `style_findings` finds the headers, those
  of bedrock, fusewire and groundrules among them, and Clang reads each as the
  build compiles it. `//tools/dedup` reads the bodies of functions in sources,
  so it gave the parser and the flags and not the declarations. No copy is
  checked in, so none can be stale.
- (b) `helpers search TEXT` and `helpers header PATH`. The rule
  `docs/rules/style/search-before-writing.md`, in `AGENTS.md` and in the coder
  checklist, asks for a search before a helper is written.
- (c) Not built. No program writes briefs any more: `foreman.py`, which was to
  put the selection into them, is deleted. An agent searches for what it needs
  instead, and `helpers header PATH` is the skeleton of a header that the
  amendment asks for. Embeddings did not beat the deterministic baseline in any
  of the three uses measured
  (`docs/plan/notes/embeddings-benchmark-2026-10-24/report.md`), so the search
  is by words.
- (d) Not measured. The harness of 25.111 that counted tokens a dispatch is
  deleted with the foreman. `//tools/dedup:similar_functions_all` still finds
  helpers that were written twice.

## 25.116 Parse, don't validate (russ, 2026-10-24)

russ, 2026-10-24: "I like your fourth measure of parse, don't validate. Let's
get that one in too" (clerk batch 64). The rule is
`docs/rules/style/parse-dont-validate.md` (style 1.4), written by this batch:
raw input (FUSE request fields, `statx` results, SQL rows, paths and names,
flags, environment and command-line values) becomes a typed value at the
boundary, through a constructor or factory that rejects bad input
(`absl::StatusOr`), so the code inside never sees unchecked data.

1. Inventory the boundaries first: every place raw input enters, in a table
   in `docs/plan/notes/`.
2. Convert them in slices of about 800 lines, test first: a test that passes
   bad raw input to the boundary and expects the rejection fails on the
   current code.
3. Add a mechanical check where one is possible, for example raw struct
   fields from the FUSE layer not read outside the boundary module, via a
   clang-query matcher.

Owner: not yet assigned. Dependencies: none stated at queue time.

## 25.117 Model choice by expected cost to the outcome (russ, 2026-10-24)

russ approved 2026-10-24: "queue the cost model" (the spec lived in
follow-ups F50 and F51 until this entry landed; F51: "Let's prioritize the
cost model. If we burn through credits before we have it, we may end up in
a bad state."). A model is chosen by its expected cost to the outcome, not
by a fixed chain order: "we still want ... lowest cost to a merge, or for
a researcher lowest cost to useful research completed ... As the perishable
quota approaches its expiration date, its effective price decreases,
reaching zero at the moment of expiration" (russ, 2026-10-24). Survey
first: the routing literature survey
(`docs/plan/notes/routing-survey-2026-10-24.md`, F52, fact-checked) is the
prior art on routing and cascades (FrugalGPT, RouteLLM and the rest); its
eight recommendations are adopted where they fit (25.120 names the places).

- **Slice a (merged 2026-10-24, fc20e2ca).** `cost_model.py data`: per role
  (worker, fix, review, survey, clerk) and per answering model, over a
  window: jobs, tokens, the pool-percent used per dispatch (foreman's
  usage.before/after, through `quota_share`, so an agy review on Argon
  counts against Argon), dollars for paid rows that record a cost, list
  price for Claude sessions, and outcomes — workers: merged, fix rounds;
  reviewers: findings by severity and how many were fixed — from
  `docs/plan/dispatch-ledger.tsv` and `docs/plan/review-findings.tsv`.
  Unmeasured cells stay unmeasured.
- **Slice b (merged 2026-10-24, fc20e2ca).** `pool_price`, the pool price
  function, demand-aware: the price of one more point of a pool now, from
  what remains, the time to its reset and the forecast demand (the queue's
  remaining steps times the measured cost per merged step and the recent
  merge rate). Quota left beyond the forecast demand before the reset
  costs nothing; the price falls to zero at the reset; a pool at its limit
  is unavailable; paid API keeps its dollar price (an exchange rate from
  russ's budgets, capped at a replacement price of 1). The survey's
  scarcity-ratio formula (its section 4.3) is the starting point.
- **Slice d (merged 2026-10-24, 454a2d56).** `cost_model.py plan` (which
  queued steps to dispatch now, on which pool) and the dashboard's
  cost-model section, per pool: spending over time against its target
  line, the forecast at reset, the price now and its curve falling to
  zero, and which model and pool `pick` chooses per role, with the models
  passed over and why.
- **Slice c (merged 29fc5d12; 25.124 (F8) merged).**
  `model_chain.py pick` minimizes expected cost to the outcome under hard
  constraints: fit from the trials; never silently down; the deciding
  reviewer from a different model family than the author (russ agreed,
  2026-10-24). The chain file is reduced to the fit set per role, and
  today's fixed order is kept as a fallback until the priced choice proves
  out. A deterministic difficulty pre-router (light versus heavy
  implementer) is a feature here, but only after slice a's data shows it
  pays.
- **Slice e (merged 10344616).** The fix slice for the post-merge shadow
  findings
  (Argon's rows of 2026-10-24 in `review-findings.tsv`: 25.111's four,
  25.117 a+b's six, 25.117d's three). Sub-orchestrator-1.

Tests first (each merged slice's tests failed at its tests-only commit).

## 25.120 The foreman review path costs less (routing survey, 2026-10-24)

Decisions on the routing survey's eight recommendations (F52; the
orchestrator decided 2026-10-24, russ informed; russ agreed to all eight
the same day: "I agree with your recommendations"). Where each went:

1. Perishable-quota shadow pricing: 25.117 slice b (merged); the survey's
   formula (its section 4.3) is that slice's starting point.
2. agy reviews receive a precomputed diff and the filtered rules in one
   turn, as claude reviews already do: this step.
3. Deterministic truncation of tool output and masking of observations in
   long worker sessions: 25.112 (amended), never truncating failure lines.
4. A verifier cascade: the Bazel build and
   `bazel test --config=fast //tools/...` must pass before any LLM review
   or escalation is spent: this step.
5. An AST skeleton and symbol-slice localization in briefs: 25.115
   (amended), citing Agentless at about 2.3x-3.6x cheaper than SWE-agent
   (corrected from the draft's 4x-8x).
6. A deterministic difficulty pre-router (light versus heavy implementer):
   a feature of 25.117 slice c, after slice a's data shows it pays.
7. Prompt prefixes kept stable (rules and brief first, the varying part
   last) so cache reads hit: this step.
8. Content-hash memoization of decomposed small-model checks: 25.106
   (amended).

The step, for the foreman review path (M0, after 25.118, which merged
4eac4e30..504d7f01). (2) `run_review` gets the diff
`_collect_diff_for_prompt` already builds for claude reviews, within its
diff budget, and 25.68's filtered rules, so an agy review is one turn with
no tool loop of its own. (4) foreman runs the Bazel build and
`bazel test --config=fast //tools/...` itself; a failure goes back to the
worker as a fix round, and no reviewer token or escalation is spent on a
commit that fails the deterministic gate. (7) prompt prefixes are stable:
rules and brief first, the varying part last, so consecutive dispatches
hit the cache (reads at 0.1x against creation at 1.25x).

Tests first. Measure each with 25.111 before and after. Runs as foreman
25.120 in lanes/lane-1 on Go (F56); the Go week ran out mid-run
2026-10-24 ~11:00 PDT, so it reruns at the Go reset, Sun 2026-10-25 17:00
PDT (F73).

## 25.121 One host-wide cap on Bazel builds; a shared toolchain (2026-10-24)

From the perf spike
(`docs/plan/notes/perf-spike-2026-10-24.md`; orchestrator decisions,
2026-10-24, russ asked for the spike). At the head of the tooling work.
The spike's 12-hour window found 15 Bazel servers on 8 cores at once, CPU
pressure at 84% (`/proc/pressure/cpu`, some avg60 84.36), and 1,859 test
runs flagged `[load-starved]` in the testlogs.

1. A `tools/bazel` wrapper (bazelisk runs `%workspace%/tools/bazel`) takes
   one of N host-wide slots, via `flock` on slot files under
   `~/.cache/dcfs`, before any build, test, run or coverage, and waits in
   the foreground. N is measured and cited in the wrapper
   (`rule-numbers-cite-their-source`); the spike's 15 servers on 8 cores
   is the figure to beat.
2. Bazel's repository cache and the extracted LLVM toolchain are shared
   across output bases, keyed by the pin's hash as CI does (26.16b), so a
   new output base does not re-extract 2.1 GB (the spike found 15 copies,
   31.5 GB, about 1.8 hours of extraction CPU).

*Test:* test first: with every slot held by fakes, a build waits and then
runs; `bazel query` and other non-building commands take no slot (each
fails first).

Owner: not yet assigned.

## 25.122 Only the changed test targets run at --first (2026-10-24, corrected)

The spike's first wording of this step ("test_first_tool judges only the
targets a slice can affect") was a misdiagnosis taken from the spike
without checking: `tools/test_first.cc` already selects targets — the
tests owning the changed files and the tests of changed packages
(`Query`, about lines 600-640) — and runs plain `bazel test` (about lines
248-256), so Bazel's cache already skips unaffected tests in a warm lane
(russ pointed this out, 2026-10-24). The real costs are elsewhere: a
slice touching a shared input legitimately invalidates every test that
reads it, twice (24.2 changed `boot.sh`, which every QEMU test reads),
and CPU starvation, which is 25.121.

So: at the `--first` commit, run only the test targets whose own test
sources changed in the tests-only commit; the rest only need to pass at
`--last`. Measure the saving on 25.104's and 24.2's history checks before
and after. *Test:* test first: a fixture branch whose tests-only commit
touches one test's sources runs only that target at `--first` and the
full selected set at `--last` (fails first).

Owner: not yet assigned.

## 25.124 Model chains name the foreman backends (foreman-2, 2026-10-24)

Follow-up F8; the survey is
`docs/plan/notes/model-chain-backends-2026-10-22.md`. A chain entry today is an
OpenCode model (`provider/model#variant`), so a chain cannot say "Gemini
through agy" or "Haiku on the Max subscription", and the cost model's routing
(25.117 slice c) needs it to. Step 25.118 adds foreman's third backend,
`opencode`, chosen for any `provider/model` name; this step must agree with it
(read its branch, `step-25.118`, or main once it lands).

The survey's option B with the ambiguity removed: two provider names are
reserved for foreman's own routes, `agy` (the agy CLI, Gemini) and `max` (the
claude CLI, the Claude subscription), as in `agy/gemini-3.8-flash-high` and
`max/claude-haiku-5-5#low`. Every other provider is an OpenCode provider and
runs on foreman's `opencode` backend. The chain file refuses an OpenCode
provider of either reserved name in `[providers]`, so a mark on `max` or `agy`
means that route's pool and nothing else.

1. `model_chain.py` knows the routes: `agy/MODEL` takes no `#variant` (the
   level is in the model name); `max/MODEL#EFFORT` takes one of claude's
   effort levels. `pick` prints the entry as today.
2. A new command, `foreman-args ENTRY`, prints the foreman flags for an
   entry, one per line pair, so the dispatcher passes them without
   translating by hand: `max/M#E` gives
   `--backend claude --model M --effort E`; `agy/M` gives
   `--backend agy --model M`; any other `provider/model#variant` gives
   `--backend opencode --model provider/model#variant` (whatever form
   25.118's backend takes; if it takes the variant apart, follow it). A bad
   entry exits 2 with why.
3. The weekly pools: a provider kind `subscription` for `max` and `agy` in
   `[providers]`; the orchestrator marks a route exhausted by hand
   (`exhausted max --until WHEN`) from foreman's meter reading, as the survey's
   option 1 says. No meter parsing here.
4. Documented in `tools/agents/README.md`, "model_chain", in
   `docs/rules/orchestrator/` (the "Model chains" prose, through
   `rules_gen`), and in `tools/agents/testdata/model_chains.example.toml`.

Owner: dcfs-implementer (Claude through foreman).

*Test:* `//tools/agents:model_chain_test` (each fails first): a reserved
route parses and picks; `agy/M#V` and `max/M#bogus` are refused with the line;
`[providers]` naming `max` or `agy` as anything but `subscription` is refused;
`foreman-args` for each route, and for a bad entry; a mark on `max` covers
`max/*` and not an OpenCode provider's entries.

## 25.125 Research notes are fact-checked (foreman-2, 2026-10-24)

Follow-up F47. russ, 2026-10-24: "Please adopt this chain and the
researcher-plus-fact-checker-split", and he agreed the same day that a
deterministic citation checker runs first. Item (a) of F47 is 25.124; item (c)
was superseded by 25.118 (foreman claude runs may fetch and search the web).
What is left:

1. **Roles.** `dcfs-researcher` and `dcfs-fact-checker` join `ROLES` in
   `tools/agents/model_chain.py`, so a chain can name them (the orchestrator
   writes russ's chains into his chain file). Their briefs: a researcher
   answers a question with a note under `docs/plan/notes/` in which every
   claim cites a fetched URL or a repository `path:line`, and every claim it
   could not verify is marked `UNVERIFIED`; a fact-checker, of another model
   family than the researcher, fetches each citation and reports, per claim,
   `supported`, `not supported` or `cannot tell`, changing nothing. The
   briefs live in `.claude/agents/` (with `.opencode/agents/` pointing at
   them, as for the other roles); `.claude/` is denied to the foremen, so the
   step's report gives their exact text and the orchestrator adds them.
2. **The citation check**, `tools/agents/research_check.py NOTE`, deterministic
   and run before the fact-check: each URL fetches with a 2xx answer (a
   host-tool timeout per fetch, docs/style.md 1.11: a remote server cannot
   signal that it is stuck); an arXiv id's title on arxiv.org matches the
   title the note gives; each number the note quotes from a page appears on
   that page; each repository `path:line` names a tracked file with that
   line (reuse `citation_screen.py`'s repository-citation parsing rather than
   a second copy). It prints one line per failed citation and exits 1 when
   any fails. Fetched text is untrusted data: the tool only compares
   strings, never runs or follows it beyond the one URL.
3. **The rule**, a rule file in `docs/rules/process/`: a research note lands
   only after `research_check.py` passes on it and a fact-checker of another
   model family has checked it, and its head names both models
   (`Researched by: MODEL`, `Fact-checked by: MODEL`), with russ's words
   above. A
   `repo_shape` check that a note with a `Researched by:` line also has a
   `Fact-checked by:` line naming another family is the mechanical half.

Owner: dcfs-implementer (Claude through foreman).

*Test:* `//tools/agents:research_check_test` with a fake fetcher (no network
in tests): a dead URL, a wrong arXiv title, a quoted number missing from its
page and a repository line past the end of its file each fail, and a note
whose citations hold passes; `//tools:repo_shape_self_check_test`: a note
with no fact-check line, or one by the same family, fails; model_chain
accepts the two new roles (each fails first).

## 25.127 foreman wakes the orchestrator when a run ends (foreman-2, 2026-10-24)

Follow-up F44. 25.110's foreman finished at 01:41 on 2026-10-24 and sat an
hour unnoticed: the OpenCode orchestrator that started it was gone, and the
Claude Code session that inherited it got no notice. At every exit, success
or failure (a refusal before the run, a failed run, a finished one), foreman
calls `~/.config/dcfs/wake-orchestrator.sh` as the sweeps do (25.69), with
the message `STEP finished: VERDICT; summary PATH`. A run's end is then
noticed whichever session started it. The command is a flag with that
default, so the tests inject a fake and the target stays in the one script
(F38); a missing script is
reported on stderr and does not change foreman's exit status. An interrupt
(Ctrl-C) wakes nobody, since whoever pressed it knows. The wake is
documented in `tools/agents/README.md`, "foreman".

Owner: dcfs-implementer (Claude through foreman).

*Test:* `//tools/agents:foreman_test` with a fake wake command: a finished
run, a failed run and a quota refusal each call it once with the step, the
verdict and the summary path; a missing wake script leaves the exit status
as it was (each fails first).

## 25.130 setup_lane and squash-merged lanes (foreman-2, 2026-10-24)

Follow-up F58. Two faults found on 2026-10-24:

1. `tools/agents/setup_lane.py` scans `/proc` for processes whose working
   directory is in the lane and crashes with `PermissionError` on
   `/proc/<pid>/cwd` of a root process (pid 100), so it cannot be used. An
   entry it may not read belongs to another user, so it is not one of ours
   and is skipped, not an error; any other failure still is.
2. The dashboard shows a lane's branch as "awaiting merge" after its step was
   squash-merged (lane-1 after 25.110), because a squashed commit is not an
   ancestor of the branch. A branch whose step has a commit on main with the
   same subject prefix (the merge procedure's squash, process 4a) is merged.

Owner: dcfs-implementer (Claude through foreman).

*Test:* `//tools/agents:setup_lane_test`: a fake `/proc` with an unreadable
`cwd` entry is skipped and a readable one in the lane is found;
`//tools/agents:dashboard_test`: a branch whose step's squashed commit is on
main is not "awaiting merge" (each fails first).

## 25.131 VLOG's own local is no const_local_value (foreman-2, 2026-10-24)

Follow-up F71. The `const_local_value` matcher
(`tools/style_matchers/const_local_value.query`) reports the const local that
a logging macro such as `VLOG(1)` declares in its expansion, which no one
writes, so a function that logs at verbosity costs an allowlist row, and 25.10b
wrote `if (VLOG_IS_ON(1)) LOG(INFO)` to avoid one (`NoteXattrRace` in
`dcfs/dir_cache_fs.cc`). Find what the expansion declares (read the pinned
Abseil logging macros), exclude it in the matcher the way `gtest_` locals are,
with a fixture both ways, remove the allowlist rows that only it caused (the
list only shrinks), and turn `NoteXattrRace` back into `VLOG(1)`.

Widened by russ, 2026-10-24: "the const_local_value check should exempt code
that comes in from third-party macros entirely". So the matcher skips any
declaration whose spelling location is inside a macro defined outside our tree
(Abseil, the standard library, kernel and libfuse headers, and the rest); a
macro of our own is still checked. Cite the clang AST matcher docs for what is
used (`isExpandedFromMacro`, or the spelling location's file). The test gains a
fixture showing that a local a macro of our own declares is still reported.

Q, open. F112 widens the same exemption to all style matchers: third-party
macro expansions are not ours to change, our own macros stay checked.
Use a shared matcher fragment where clang-query permits it, test both
origins first, and remove the allowlist rows freed. The evening handoff
records only the narrow branch work, not a merge of this widened scope.

Owner: dcfs-implementer (Claude through foreman).

*Test:* `//tools:style_matchers_test`: a `VLOG(1) << x;` in the good fixture is
not reported, while a written `const int n = 1;` beside it still is (fails
first).

## 25.132 Unsupported xattr names answer as the backing (foreman-2, 2026-10-24)

Follow-up F70, from 25.10b's correctness review (suspected, pre-existing):
`IsNoSuchXattr` in `dcfs/backing.cc` folds `ENOTSUP`/`EOPNOTSUPP` into
"absent", so dcfs answers `ENODATA` where a native `getxattr` may answer
`EOPNOTSUPP` (`xattr_resolve_name` in the kernel's `fs/xattr.c`: a name with
an unknown prefix, or a filesystem without that handler). Read the pinned
kernel's code first (`~/Sources/linux`, the tag `third_party/linux` pins) and
the man pages (getxattr(2), listxattr(2)), and say for each operation
(getxattr, listxattr, setxattr, removexattr) what the backing answers for an
unknown namespace prefix and for a filesystem with no xattr support. Then a
native differential test in QEMU, first: the same call through dcfs and on the
backing gives the same errno; if it does not, the fix is part of this step
(behave like the backing). If the suspicion is wrong, the step records why,
with the test kept.

Owner: dcfs-implementer (Claude through foreman).

*Test:* a QEMU guest test comparing dcfs and the backing for `user.`-less and
unknown-prefix names on getxattr, setxattr and removexattr (fails first if the
answers differ).

## 25.133 foreman matches each reply to its message (foreman-2, 2026-10-24)

Follow-up F86. foreman sends a held claude session one user message at a time
(the worker's prompt, `/context`, `/compact`, each fix round) and takes the
next `result` event as that message's answer. A turn can also end without a
message: a background task that the worker started finishes after its turn,
and the CLI answers its notification in a turn of its own. In 25.105 that
unsolicited turn came after fix round 1; foreman took it as the answer to
`/context` (pause3), then took `/context`'s answer as fix round 2's reply,
which "ended without JOB-COMPLETE" before the model saw the fix message
(`~/.cache/dcfs/foreman-runs/25.105/pause3.jsonl`, `fix2.jsonl`). Every reply
after an unsolicited turn is shifted by one.

Match each result to the message it answers by what the stream says, not by
order: read the stream-json docs and the recorded streams for an id that ties
a turn to its user message (a `uuid` on the events, or the user message's own
echo), and use it; if the stream has none, an unsolicited turn is told apart
by what started it (a `task_notification` event before it, with no message
sent) and is recorded, not taken as an answer. Say which, citing the docs or
the recorded events.

Owner: dcfs-implementer (Claude through foreman).

*Test:* `//tools/agents:foreman_test` with the fake CLI emitting an extra turn
after the worker's turn (as in 25.105's recording): the next message still gets
its own answer, the fix round runs, and the extra turn is in the session's
record (fails first).

## 25.134 An opencode worker runs in its lane (foreman-2, 2026-10-24)

Follow-up F89 (and F113). `run_opencode` in `tools/agents/foreman.py` starts
`opencode run` with `cwd` set to the lane but `PWD` inherited from whoever
launched foreman, and `opencode run`, a client of a background service, takes
the session's directory from `PWD` (the fault 25.97b fixed in `site_edit.py`).
So the worker runs in the launching checkout: on 2026-10-24 two Sol runs saw
`/tmp/opencode/sub-orch-2-lane` instead of their lanes, and a 25.129 run
started from `~/Sources/dircachefs` cherry-picked six commits onto main.

1. `opencode_env` (or the call) sets `PWD` to the lane, for workers, fix
   rounds and reviews alike.
2. foreman refuses to go on when the opencode session's directory is not the
   lane: read the directory the session reports (the session export or the
   stream's first event, whichever records it; cite the recorded event), and
   fail the run with both paths if they differ, so the fault cannot come back
   silently.

Owner: dcfs-implementer (opencode through foreman), with a deciding review by
another model family.

*Test:* `//tools/agents:foreman_test` with the fake opencode: the command's
environment has `PWD` equal to the lane; a fake whose session reports another
directory fails the run with both paths (each fails first).

Status: H, merged `77008bcf..0d22e6ab` on main
(`3ec7ca8a..3f1350dc`), including the unreadable-export refusal.

## Entries reconciled on 2026-10-24

The milestone table's priority order governs these entries. "Merged"
names main evidence, not merely a finished worker branch. The inventory
and evening handoff supply earlier landings; the newer history range is
`3ec7ca8a..3f1350dc`. Every open implementation starts with its failing
test, uses the existing checks and is reviewed before merge.

## 25.118 foreman's OpenCode backend (H, merged)

F49; merged `4eac4e30..504d7f01`. Whole steps, clerks, surveys and
reviews can spend Go and free models through `opencode run`. Match the
agy/claude backends: quota guard, ledger, refused-call report and
JOB-COMPLETE. The backend's lane and commit-message defects remain
F66/F68 and 25.134, not unfinished initial-backend delivery.

## 25.119 Lane-ahead counts from main (H, merged)

F53; merged `93f3f993`. russ reported lanes 1-4 as "unknown". A lane's
own main ref lacks new main commits, so count ahead against the actual
main history rather than treating the missing ref as an unknown lane.

## 25.119b Shadow findings on lane-ahead counts (H, merged)

F64; merged `19f50e0d`. Correct the README's old unknown/ahead-?
description, remove or test unreachable dashboard fallbacks, cover the
escaped ahead-? HTML and drop dead fake-runner rules. Verify each
shadow finding before changing it; this is distinct from 25.119's fix.

## 25.123 One switch for wake routing (H, merged)

F60; merged `4250b8f8..72344c92`. russ: "Yes, queue the change to
wake-orchestrator.sh" (2026-10-24). `wake_orchestrator.py` reads the
configured Claude Code or OpenCode target; errors are reported, never
used to start a second orchestrator. The external script is a wrapper.

## 25.126 Recognize Go quota refusals (H, merged)

F67; merged `96e717bd`. Classify "Go usage limit exceeded" as provider
availability, mark opencode-go exhausted until the meter's reset (or
the documented five-hour fallback if unreadable), and allow fallback
instead of repeatedly offering an unavailable provider. Tests first.

## 25.128 Perishable-pool reserve (H, merged)

F74; merged `86c4f794..b1291acb`. russ approved the reserve gate and
dashboard spending model on 2026-10-24. Gate Go jobs by remaining reserve
and show that reserve, rather than mistaking a spending line for it.
This supplies the gate 25.129 extends to paid-provider dollars.

## 25.129 OpenRouter and OAuth guardrails (H, merged)

F75/F76; russ: "Sounds good" (2026-10-24). Main evidence:
`d3148776..5e6d01a6`, `79a902d5`, in `3ec7ca8a..3f1350dc`.
Read the provider balance before each OpenRouter job; refuse below $10
or past $5 spent that day, and output prices above $2/M unless explicitly
allowed. Record dollars and show balance, daily spend and jobs left.
Refuse openai/* unless the active credential is OAuth, not a billable
API key. Keep keys out of logs. Failed snapshots preserve good balances.
F116 remains open: provider-dollar accounting must replace or correct
the roughly tenfold-understated opencode estimates; keep long jobs off
OpenRouter until real generation/activity costs are reconciled.

## 25.140 Install the commit-msg hook (H, merged)

F78; russ: "OK" (2026-10-24). Merged `a5bfdfc5`.
The hook runs CI's `commit_subjects.sh --stdin-messages`; setup_lane and
foreman set hooksPath in lanes, and an install target plus README cover
fresh clones. Main's hook was installed with russ's approval. Test a
73-column refusal and a valid message first.

## 25.141 Flat namespaces and constexpr values (Q, dropped)

Dropped with row F79 (russ, 2026-12-28: "drop these").

F79; russ: "Agreed with your recommendations on the namespace fixes,
and the Cwd() rule you proposed" (2026-10-24). After 25.147:
enforce flat namespaces (dcfs, syscalls, sqlite3, anonymous; named
extension-point exceptions such as Abseil specialization), move bench
into dcfs, and change DirFd::Cwd() to DirFd::kCwd. A fixed constexpr
value is an inline constexpr kName, not a returning function. Flag
parameterless single constant-expression returns; exempt only virtual
functions and externally required names, each named in the matcher.
No general allowlist: russ, "otherwise why would we want to allow it?"
Fixtures fail first, then conversions through the rewrite runner.

## 25.142 ChatGPT Plus meter (H, merged)

F76; merged `e1de39c6` (inventory). The standalone codex_meter reader
uses the OAuth `/wham/usage` endpoint. This is not completion of the
pool/reserve/router/dashboard integration: 25.161 and 25.161a carry it.
Never print the credential; fixture responses test parsing and failures.

## 25.143 A failed probe gives no answer (Q, open)

F80; russ: "A failure to check whether a path exists does not mean that
the path does not exist ... I agree. Do it." (2026-10-24).
Add the rule, a rejecting matcher for `return <Status>.ok();` predicates
and an advisory fallible-bool matcher; audit every predicate. Fix
bench/dm_delay.cc's Exists, polling and ignored mknod error, and the
bench comparisons with fault tests first. IgnoreError needs a why-comment
matcher and a separate list of sites russ reviewed himself. 24.10 owns
the formal probe outcomes. This small fix need not wait for 25.147.

## 25.144 Every applicable check reaches every binary (Q, open)

F82; russ: "Don't just do it to banned_symbols_test. Scan every binary
with every check, where applicable." (2026-10-24). Inventory each
mechanical check's included targets/paths, exclusions and reasons first:
banned symbols, tidy, matchers, repo_shape, syscall/gated-file tests,
test-first, diff coverage, existing shell/Python checks. Widen each to
everything it applies to; a target-scope check prevents new C++ targets
escaping. Fix findings or ratchet a reasoned list down. No new Python
check, coverage or census machinery: F108 ports the harness instead.

After 25.147, convert the escaped libc calls (printf family, scanners,
number parsing, string copying/concatenation and strtok) to Abseil,
citing its strings guide. russ: "let's ban sprintf and snprintf in our
codebase. Same goes for fprintf, printf, etc. all the functions that
Abseil provides substitutes for." Remove bench's WaitMounted polling
and fixed RSS settle sleep and the escaped shell waits. Activate
waiting_loops only after 24.11 removes the daemon loops. Test first.

## 25.145 Descriptor views and no Leak (Q, open)

F83; after 25.147 and 25.141. russ, 2026-10-24: "Let's introduce a
FileDescriptorView type (to match naming convention with e.g.
string_view)"; "Agreed to keeping DirFd". A lifetime-bound non-owning
view stores the int from FileDescriptor&, never AT_FDCWD. Non-owning
syscall parameters take the view. DirFd accepts a view or kCwd only for
*at calls. Remove BorrowedFd; raw-int views require passkey-gated
FdAccess::View, still controlled by fd_raw_users.txt. Compile-failure
fixtures prove outsiders cannot forge a view or pass kCwd elsewhere.

russ: "I want to know the cases we intend to leak a fd. I suspect
they're not correct and we can remove it entirely". Remove Leak:
DaemonLock owns HoldDaemonLock's fd until after RemoveDaemonFiles;
the forked kernel-facts child holds a vector until _exit. Test lock
lifetime first. Then ban const FileDescriptor& except the named view/
DirFd constructors and deleted copy operations; non-const references
that may reset or close remain allowed. russ: "Once we implement
FileDescriptorView, let's ban `const FileDescriptor &`".

## 25.146 Descriptor-leak and inherited-fd census (Q, open)

F84; after 25.145. russ agreed without a Leak registry (25.145 removes
Leak), asking: "Will the census be slow? If so, let's do it only during
asan or similar." (2026-10-24). A listener in every test binary compares
/proc/self/fd before/after each test and names leaked fd targets;
spawned children reject inherited fds beyond 0, 1, 2. Wrap records open
stack traces only under ASan. Test leaks and missing O_CLOEXEC first;
fix tree findings or ratchet a reasoned list. Measure suite cost with/
without the census: if census alone exceeds about 1%, move it to ASan
too. These are acceptance measurements, not schedule estimates.

## 25.147 Compiler-based mechanical rewrite runner (Q, open)

F85; russ: "Let's do this refactoring tool work before we do any more
large-scale refactors." (2026-10-24). The prebuilt libstdc++ tools cannot
load our libc++ plugin. Resume after 25.160 with source-built Tooling:
Clang Transformer rules registered in clang-tidy, the style aspect's
real flags, apply-replacements, failing fixtures and a dry-run
DirFd::Cwd-to-kCwd pilot. Prefer static registration to duplicate loaded
runtimes; require wide mechanical changes to use the runner. Gates
25.141, 25.144 conversions and 25.145, not the small 25.143 fix.

## 25.148 Correct pool labels and small meter decreases (H, merged)

F77; merged `5be6e0bd`. Name the actual pool rather than "Claude week"
for every reading. A fall up to two points is a reading with a note,
not an error; refuse larger falls as misreads. Fixtures fail first.

## 25.149 Adopt hermetic-llvm (Q, open, low priority)

F117; after 25.160a-h. russ, 2026-10-24: "I was worried about compile
times if there's no prebuilt. Since there is one, adopt it as a
low-priority item." Survey first: BCR llvm/hermeticbuild's prebuilt
compiler and source runtimes, pin 22.1.8 throughout, static Debian glibc
support (README documents musl), dependencies under the linked/loaded
one-copy scope, replacements for toolchains_llvm/sysroot/extraction/
runtime debs, and overlay reuse. Then tested slices; this does not
delay option A or silently expand it into a source compiler build.

## 25.160 Source-built LLVM Tooling survey (Q, merged)

F100; survey merged `638ebc3d` in `3ec7ca8a..3f1350dc`:
`docs/plan/notes/llvm-from-source-2026-10-24.md`, section 5 supplies the
slices below. Survey completion does not mean the tools are built.
russ: "Our repository should have at most one copy of any library, to
avoid diamond dependency problems like this. If this means we have to
stop using the prebuilt packages, so be it."

F115 resolves scope: "Linked/loaded only, however if we start linking
against something that we already use without linking (LLVM is today's
example), then the rule starts applying to the dependency." Guest
userlands and host tools remain outside until linked/loaded. russ chose
"Ok to your option A for now" (tools only), and "In general I'd prefer
leaving our third-party dependencies unmodified." No carried overlay
patches. The full-build budget question (25.160c) is closed: russ, 2026-11-02,
asked "Do we need a build budget?" and the answer is no.

## 25.160a One-copy check and baseline (Q, open)

After the survey; before the other slices. Start with duplicate-library,
unclassified-pin and stale-exception fixtures. Use the module graph,
pre-collapse SBOM inputs and per-product linked closures to classify
providers/versions, with reasoned shrink-only exceptions. Check linked
binaries for mixed C++ ABIs/duplicate markers and ASan ODR violations,
reusing 25.144's scope. Cover existing lock checks only where present;
do not build new Python-specific machinery. F100's four-layer request
is narrowed by F108 and F115, not an excuse for a parallel Python toolset.

## 25.160b Pinned source overlay and Support (Q, open)

After a. Pin llvm-project 22.1.8, shared with the toolchain SBOM pin;
configure X86 only, compression/pfm disabled and empty dependency stubs
tested empty. First a guest test links Support/StringRef; then fetch
and build Support. Test source/toolchain tag agreement; record cold and
warm build measurements. No compiler replacement or overlay patches.

## 25.160c Static source-built clang-tidy (Q, open)

After b. No build budget (russ, 2026-11-02: CPU is not a perishable
resource and the builds are needed whatever they cost): every build runs
through `bazel_gate.py`, which schedules Bazel against the lanes' presubmits;
report the measured cold and warm times and the disk the output base uses, and
raise it with Main only if disk use threatens the machine. First
test version 22.1.8 and a statically registered Transformer fixture's
diagnostic and fix-it. Build tools optimized through a target transition,
not a global opt build; measure real cold/warm costs. No user swap yet.

## 25.160d Swap tool users with goldens (Q, open)

After c. Build query over ClangQuery.cpp and the format/replacement tools;
first compare matcher/inventory/style_fix output against prebuilt
22.1.8, byte for byte on dcfs and tools. Investigate differences, then
switch style actions and remove their libstdc++/libgcc_s/libz runtimes.

## 25.160e In-process Clang Tooling (Q, open)

After c; a fixture binary parses and counts AST nodes through Tooling,
failing first. Expose the in-process libraries to 25.27a; no libclang
shared object or JSON dump. Share the same library providers as tidy.

## 25.160f Retire prebuilt Clang-based tools (Q, open)

After d/e. Test extraction skips the replaced tools and libclang-cpp
where toolchains_llvm permits it; unused clangd is not rebuilt. Record
refetch/disk savings and document what the compiler still needs.

## 25.160g Unpatched cost levers (Q, open)

After c; measure each flag such as --force_pic separately, before/after.
F115 rejects carried patches: drop the proposed prebuilt-tablegen label
patch and AllTargetsCodeGens dependency patch. Do not reintroduce them
as a build-time workaround or silently modify upstream's overlay.

## 25.160h CI tools cache (Q, open)

After the tool build is measured. First demonstrate the cold workflow's
failure with tools in the graph; add a tools cache keyed by LLVM pin
and flags, saved on a miss. Validate cold and warm behaviour. Any build
budget approval stays explicit, not an invented calendar estimate.

## 25.161 Dashboard repair pass (H, open)

F103; after merged 25.129. russ, 2026-10-24: "Lots of info in it looks
stale, broken ... or incomplete (there's no OpenAI on the cost model)".
Repair the stale/incomplete panels: Plus in the cost model and reserve/
router wiring (F76), free-pool chart labels, server-measured busy state,
no straight-line weekly forecasts and current fitness sources. Quota
rows split to 25.161a. F131 adds the stale published-data failure: upload
reminders must fire on foreman completion/Stop, not only post-Agent,
or visibly expose data age. Test each repaired panel and trigger first.
F103's eleven-item private brief is not in this lane; the row's named
items are retained here, not an invented reconstruction of the rest.

## 25.161a Plus and Go quota rows (H, open)

Split from 25.161/F76/F103: show the Plus and Go quota windows with
pool-correct labels, usage, resets and unavailable/error state from
their authoritative meters. Wire the merged Plus reader rather than
building another one. Fixture readings test all rows before the wiring;
coordinate the cost-model/reserve integration in 25.161.

## 25.162 Haiku reviews and surveys really run on Haiku (H, merged)

F102/F130; main commits `4001836d`, `afa505fe`, `831b2369` in
`3ec7ca8a..3f1350dc`. Read-only plan mode upgraded Haiku to Sonnet,
spending Max on the wrong model. Reviews and then surveys use dontAsk,
explicit read-only tools/allowedTools and strict MCP configuration;
fake-CLI haiku_plan_upgrade tests fail first. F130's survey follow-up
is delivered by `831b2369`, not another open step.

## 25.163 Trust metrics (H, dropped)

Dropped (russ, 2026-12-28: "drop these"): the dashboard it fed is gone.

F107; after 25.161 and 25.144's scope inventory. russ's second goal:
"(2) find a way I can trust the code an AI generates" (2026-10-24).
Dashboard and cost-model figures show escapes per merged step by week,
from findings/ledger, and mechanization coverage from the rule inventory,
weighted by actual check reach. Keep unknowns unknown. Known fixture
findings and scope tables must produce exact expected figures first.

## 25.164 Port Python and shell harness to C++ (H, open)

F108; survey first, after Q's 25.160, 25.147, 25.144, 25.145, 25.146.
russ, 2026-10-24: "This is why I said to remove all the shell scripts
and rewrite it in C++. Python ideally should get rewritten too. Let's
add it to the plan, but I'd like to land some of the C++ tooling we have
planned before we embark on such a massive effort. I *don't* want to
build a separate set of agent harness tooling for Python that largely
duplicates what we're doing in C++."

Inventory tools/ Python and shell by size and role, then propose slices
with trust-critical gates/reviews first, model_chain and meters next;
name anything that stays Python and why. Ports must meet the same C++
checks, branch coverage and descriptor census as dcfs, with behaviour
tests first. No new Python-specific checking machinery in the meantime.

## 25.165 Retire redundant process and tooling on evidence (H, open)

F109; russ, 2026-10-24: "I'm a little concerned about adding too much
process and/or tooling such that it is redundant ... I'm not sure we
have any way of knowing when the process or tooling we have is
unnecessary." Checklist first asks whether an existing check missed
scope (widen it), or a type can prevent the mistake; only then add a
check. Each addition names the observed mistake. After 25.144's
inventory, measure firing, overlaps on bad fixtures and costs (runtime,
allowlists, overrides, agent tokens); sweeps recommend keep/merge/delete
after an evidence-chosen merge count. Agent-added checks may be retired
by the orchestrator; russ's rules go to him with the numbers. Reuse C++
machinery, not a new parallel Python harness checker.

## 25.166 Reliable Claude meter without retries (H, done)

F104. Intermittent "usage panel not found" refuses otherwise runnable
jobs. Find the cause, including colliding interactive reads. Serialize
with flock or reuse an age-checked cached reading; do not retry. A
fake concurrent read/missing panel fails first, and stale cache cannot
authorize a job. High priority because a meter failure blocks work.

Selected mechanism: the existing Python/Linux blocking `flock` primitive
under `~/.cache/dcfs`, held through child reaping and PTY closure. Start
the panel deadline after acquisition; let foreman wait without an outer
deadline. Prefer fresh serialized readings to an age-validated cache or
a coordination service; preserve unreadable-meter and real-quota refusals.
Test lock lifetime and contention with process handshakes, not timing.
Collision causation remains a hypothesis, not an established incident cause.

Merge-ready on step-25.166f; pending fast-forward, not merged to main.
Implementation: 9dfbffd1 (satisfies F104). Final Haiku review approved
2026-10-25; test-first ACCEPTED, with both failures in direct probes.
Dispatcher observed 87/87 fast-tools after rebase. F120/F121 remain open
for dashboard outer deadlines/external cleanup and EOF handling.

## 25.167 Wakes return to the dispatcher (H, open)

F105; next foreman change. A sub-orchestrator's completed job must wake
its dispatcher, not always main. Pass the dispatching session's wake
target through the environment to foreman; unset retains main as the
fallback. Test both Claude Code and OpenCode routes and the fallback
first. Reuse 25.123/25.127 routing, not a second wake mechanism.

## 25.168 Refuse busy lanes and preserve branch work (H, open)

F87/F111/F118; after merged 25.140. Before branch setup, reuse recorded
agents and process checks to refuse a lane in use (24.11 collided with
25.140). Refuse to reset a branch holding commits main lacks unless
explicitly continuing it; checkout -B previously lost 25.129's tip.
Run lane setup every time, copying the gitignored machine instructions
into the lane so restricted workers can read them. russ, 2026-10-24:
"maybe make a script to set up lanes so you don't forget to do that
copy?" Tests first: live lane refused, unmerged tip preserved, both
local instruction files refreshed before a worker starts.

## 25.169 Hermetic stub_source_anchor in CI (H, open)

F101. CI run 40123317495 on `17f5755f` fails repo_shape while local
runs pass. Inspect its test artifact, identify the undeclared guide or
cache dependency, and make the source-anchor check hermetic through
Bazel. A fixture lacking the local cache fails first and passes with
declared inputs; do not disable or weaken the check.

## 25.72f Magic-number conversion slice (Q, open)

Evening foreman-2 handoff: unmerged, WIP branch through `ea84de24`,
24 commits over `128d7a9d`; not proof of delivery. Rebase into a fresh
kept lane, preserving main's escape.cc (`fe119805`), then module tests,
full tools tier and another-family review before merge. The separately
merged file burn-downs remain 25.72/25.97c, not completion of this slice.

## Remaining unnumbered harness follow-ups (H, open)

F66/F68 follow 25.120: prompt OpenCode workers to commit by inline
heredoc, never an out-of-lane message file; test the prompt first.
25.134 fixed PWD and session-directory checking, but verify F68's full
outside-tree/private-server case before closing that broader row.
F55 defaults runs to the documented cache directory. F90 classifies
Plus quota refusals using codex_meter's reset. F114 narrows expensive
BUILD-file test-history selection under 25.122, without weakening the
last-commit gate. F116 is the real-dollar reconciliation under 25.129.
F119 adds provider-balance meters/guards and dashboard rows for prepaid
Together and DeepInfra credits: russ, "Use the $20", "my intent ... was
that you use only free credits"; never refill or charge a card. Read
provider docs first; $1 floors, balance-delta costs, no secrets in logs,
tests first. These rows have no assigned step number; do not invent one.

F88 (slow host checks) stays M2: measure then speed up or size correctly,
never weaken. F110 (no tests or conflict resolution at merge) is process
bookkeeping under H, not a code step number. F106 is this revision.
