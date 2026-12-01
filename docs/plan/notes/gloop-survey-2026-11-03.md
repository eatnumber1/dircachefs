# gloop survey: what each dcfs helper would become (2026-11-03)

Researched by: nvidia/z-ai/glm-5.3-flash
Fact-checked by: max/claude-haiku-5-5#low

By Milner (foreman-12) for Main; surveyed by GLM 5.3 Flash (a free model),
fact-checked by Claude Haiku 5.5 against the pinned source (corrections below
are applied; items the checker could not verify stay marked UNVERIFIED). This
note states no conclusion: whether to adopt nothing, adopt pieces or change our
rules is russ's call (F436).

No file changed; no commit made; no Bazel command run (nothing to build or
test), so no `.review/*.log` from `bazel test` exists. Evidence captured
directly:

- gloop source at the pinned tag:
  `https://github.com/abseil/gloop/archive/refs/tags/20260708.rc1.tar.gz`,
  sha256 `40a58eb478a8045101e4ff37d15f2cbf0b0f1db9e54fbc1ef60dceb10ec7bf01` =
  BCR `source.json` integrity
  `sha256-QKWOtHioBFEB5P830V8svwsPHbnlT7we9g3OsQ7HvwE=`
  (bcr.bazel.build/modules/gloop/20260708.rc1/source.json:3); tag commit
  `c7c43eea...` = tools/sbom/pins.json.
- The 20261006.0 tarball was fetched the same way for section 4.
- Tags from `git ls-remote --tags`
  (`git ls-remote --tags https://github.com/abseil/gloop`); BCR metadata from
  bcr.bazel.build and the bazel-central-registry repo.
- The GitHub Releases page/API was not readable (api.github.com -> HTTP
  403); anything from it is UNVERIFIED. Everything else cites a file I read.
- gloop citations use `gloop/<path>:<lines>`, the file at that path in the
  20260708.rc1 tag of the abseil/gloop repository, unless another tag is
  named.

Today's state: gloop 20260708.rc1 is in the module graph only as abseil-cpp
20260817.0's visibility-only `bazel_dep` ("should never be used directly",
bcr.bazel.build/modules/abseil-cpp/20260817.0/MODULE.bazel:44-52), and
`@@gloop+` is a listed linked repository in the shipped-deps golden,
contributing headers only (dcfs/shipped_deps.txt, tools/licenses.json,
docs/licenses.md). No
dcfs or tools file includes a gloop header.

## 1. Helper map

**1.1 Status and errno (the known case).** Ours: `dcfs::ErrnoToStatus`
(dcfs/status.h) carries the errno as a payload `kErrnoTypeUrl` holding
the error *name* (dcfs/status.h, dcfs/status.cc);
`dcfs::ProducedErrnoToStatus` adds `kOriginTypeUrl` (dcfs/status.h,
dcfs/status.cc); `dcfs::ProducedByDcfs` also reads dcfs-process-internal
errnos EMFILE/ENFILE/ENOMEM/EBADF/EFAULT as "produced" (dcfs/status.cc);
plus `StatusToErrno` (dcfs/status.h:StatusToErrno), `GetErrnoFromStatus`
(dcfs/status.h:GetErrnoFromStatus), `ErrorNameToErrno`/`ErrnoToErrorName`
(dcfs/status.h:ErrorNameToErrno), the `*ErrorBuilder` family
(dcfs/status.h:InternalErrorBuilder).

gloop's: `util::PosixErrorSpace()` / `util::PosixErrorToStatus(code, msg)`
(gloop/util/status/posixerrorspace.h:51,62-66), where the errno is the error
space's code, not a payload: `MakeStatus(PosixErrorSpace(), code, ...)`
(gloop/util/status/posixerrorspace.h:65 ->
gloop/util/status/status.h:186-188); space name `"util::PosixErrorSpace"`,
`code_to_string` = StrError, `canonical_code` = `ErrnoToCanonicalCode`
(gloop/util/status/posixerrorspace.cc:33-56). gloop's own
doc: "PosixErrorToStatus preserves the original error number, even through
serialization, while ErrnoToCanonicalStatus discards the error number"
(gloop/util/status/errno_mapping.h:51-53; errno_mapping.h actually lives under
gloop/util/status/ in this tag though posixerrorspace.h:29,59 point at the old
`//gloop/util/task/` path).

Can it keep the distinction? The errno value: yes -- as the space code, and
through gloop's own proto round-trip (gloop/util/status/status.h:125-132). The
observed-vs-produced distinction: not from gloop -- one space, one code, no
second payload, no equivalent of `ProducedByDcfs`'s internal-errno list. We
would keep `kOriginTypeUrl` beside gloop's space payload and rewrite all of
dcfs/status.cc plus every reader (StatusToErrno 127 sites/31 files;
GetErrnoFromStatus 40/14; name mapping 22/7). The meaning at stake is
docs/design.md ("Behave like the backing, only faster ... **Same
results.** Errnos ... are the backing's"): an errno observed from the backing is
the backing's answer (logged at no level), one dcfs produced is logged at ERROR
(dcfs/status.h). A swap buys nothing: dcfs/status.cc already calls
Abseil's own `absl::ErrnoToStatus`. gloop's status_macros.h:36-37 re-exports
absl's macros and defines none -- no clash with our unqualified
`RETURN_IF_ERROR` (dcfs/status.h).

**1.2 RET_CHECK.** Ours: dcfs/ret_check.h, failure returns a kInternal
`absl::StatusBuilder`, no logging, no flags. gloop's:
gloop/util/status/ret_check.h:21-53, same names ending in `util::StatusBuilder`;
on failure it logs the stack trace to ERROR (:38-39) and declares
`--ret_check_abort_on_failure`, which turns failure into FATAL (:50-53); its
target needs `:status` -> protobuf (gloop/util/status/BUILD:131-151).

**1.3 The rest of the grep:**
- `dcfs/concat.h` `CONCAT` (token pasting) -> gloop: none. Real users:
  dcfs/testonly/assert_ok_and_assign.h;
  tools/style_matchers/tidy_good.cc is a clang-tidy fixture.
- `dcfs::FixedString` (dcfs/fixed_string.h) -> none.
- `dcfs::RunProgram`/`ReadAll` (dcfs/subprocess.h) -> nearest is
  `gloop/util/process:process` (subprocess.h), a full google3 `Subprocess`; its
  target pulls `//gloop/base:linux_syscall_support` (inline raw syscalls),
  `//gloop/util/hash`, `//gloop/util/status` (-> protobuf), gloop flags,
  scheduling, process_state (gloop/util/process/BUILD:61-100). Raw-syscall base
  conflicts with "No raw syscalls anywhere ... one thin wrapper per syscall"
  (docs/rules/index-code.md).
- `dcfs::FileDescriptor`/`DirFd`/`BorrowedFd` (dcfs/fd.h) -> none: no
  RAII fd owner exists in gloop (raw `int fd` in
  gloop/util/process/subprocess.h:446,553; only `ScopedMmap`).
- `dcfs::InstanceLock` (dcfs/instance_lock.h) -> none; gloop's
  os/core/syscalls.h:128 is a bare flock wrapper, and our flock golden-list rule
  (docs/rules/index-code.md) makes a swap cost a golden-list edit for zero
  gain.
- `dcfs::SyslogSink` (dcfs/syslog_sink.h, an `absl::LogSink`) -> none;
  gloop's syslog support is a startup-flag stub (`--syslog_on_start`,
  gloop/base/init_google.cc:561-568, empty body).
- `dcfs::syscalls::*` (dcfs/syscalls.h, dcfs/syscalls_flock.h) ->
  gloop/util/os/core/syscalls.h:21-40 wraps POSIX syscalls but "will
  automatically retry the actual syscalls in cases of EINTR ... when
  appropriate". That is not a no-retry-loops conflict by itself: the rule
  `not-retry-loops` (docs/rules/style/not-retry-loops.md) says restarting a
  syscall the kernel asked to restart (`EINTR` when the caller has not
  cancelled) is not a retry loop. dcfs's own restarts in `dcfs/` are all of
  that kind, each restarting the syscall the kernel interrupted, not an
  operation that failed, and each with no cancellation to honour:
  the `waitpid` loop in dcfs/subprocess.cc:RunProgram (its caller
  dcfs/fsck.cc:RunChecker runs in the fsck.dcfs helper, which serves no
  requests),
  dcfs/session_loop.cc:SessionLoop::ServeNext (continues on -EINTR from
  fuse_session_receive_buf, between requests, so no request is
  cancellable) and
  dcfs/testonly/trace_recorder.cc:TraceRecorder::WriteLine (test-only).
  The open point is gloop's "when appropriate": whether it restarts only
  when the caller has not cancelled, and whether it ever retries another
  errno, is UNVERIFIED (the header comment is the only text read). dcfs
  looks for a caller's interrupt only at an interruption point before a
  backing syscall (dcfs/interruption_point.cc:CheckInterrupted, from
  dcfs/interrupts.h:Interrupts::Interrupted), and a syscall already blocked
  in the kernel cannot be interrupted today (the header comment of
  dcfs/interrupts.h), so a restart inside a wrapper passes no interruption
  point; that is the property to check, not a rule conflict.
- `dcfs::EscapeBytes`/`UnescapeBytes` (dcfs/escape.h) -> `absl::CEscape`
  (gloop calls Abseil's, e.g. gloop/util/tuple/components/streamable.h:399) and
  gloop/strings/escaping.h:357-411 (the Unescape family); the
  octal-versus-`\xNN` difference is UNVERIFIED (Abseil's source was not read);
  not shown identical, and the exact-inverse property behind "names are bytes"
  (docs/rules/index-code.md) would be lost.
- `dcfs::ParseProcStatus` (dcfs/proc_status.h) ->
  gloop/base/auxiliary/parsed_process_stat.h parses /proc/<pid>/stat -- a
  different file; not equivalent.
- `dcfs::LogOpenFlags`, `SessionLoop`, `Interrupts`/interruption points -> none
  (gloop's cancellation is fiber cancellation,
  gloop/thread/fiber/fiber.h:21,44-51 -- a different design; see section 2).

1.4 User counts (grep dcfs/ + tools/, `*.cc`+`*.h`; "occ / files (test
files)"; includes over dcfs+tools+bench+test):

| helper | dcfs | tools | includes |
|---|---|---|---|
| `ErrnoToStatus` | 150 / 20 (9 test) | 1 / 1 (tools/agents/foreman_owner_test.cc) | dcfs/status.h 100 files |
| `ProducedErrnoToStatus` | 39 / 11 (3 test) | 0 | ^ |
| `ProducedByDcfs` | 14 / 5 (1 test) | 0 | ^ |
| `MarkProducedByDcfs` | 5 / 4 (1 test) | 0 | ^ |
| `StatusToErrno` | 127 / 31 (17 test) | 3 / 1 | ^ |
| `GetErrnoFromStatus` | 40 / 14 (8 test) | 1 / 1 | ^ |
| `ErrorNameToErrno`/`ErrnoToErrorName` | 22 / 7 (3 test) | 0 | ^ |
| `*ErrorBuilder(` | 113 / 27 (2 test) | 114 / 25 (4 test) | ^ |
| `RET_CHECK*` | 121 / 15 (4 test) | 3 / 2 (both tidy fixtures) | dcfs/ret_check.h 13 files |
| `CONCAT(` | 4 / 2 | 2 / 1 (fixture) | dcfs/concat.h 1 file |
| `FixedString` | 67 / 4 (1 test) | 0 | dcfs/fixed_string.h 3 files |
| `RunProgram` | 8 / 5 (2 test) | 8 / 5 (2 test) | dcfs/subprocess.h 16 files |
| `ReadAll` | 12 / 6 (3 test) | 20 / 13 (4 test) | ^ |
| `FileDescriptor` | 670 / 67 (22 test) | 146 / 43 (19 test) | dcfs/fd.h 128 files |
| `DirFd` | 385 / 34 (19 test) | 51 / 17 (12 test) | ^ |
| `BorrowedFd` | 26 / 7 (3 test) | 0 | ^ |
| `InstanceLock` | 53 / 8 (3 test) | 0 | dcfs/instance_lock.h 8 files |
| `SyslogSink` / `SyslogPriority` | 13 occ / 4 files (`SyslogSink` alone) | 0 | dcfs/syslog_sink.h 3 files |
| `EscapeBytes` / `UnescapeBytes` | 101 / 13 (`EscapeBytes`), 18 / 3 (`UnescapeBytes`) | 0 | dcfs/escape.h |
| syscalls wrappers | -- | -- | dcfs/syscalls.h 100 files; dcfs/syscalls_flock.h 8 files |

The status family and the fd/syscall layer are the big-user helpers -- and both
are where gloop either changes behaviour or costs a new linked library.

## 2. gloop/thread against our concurrency rules

What it offers over std::thread (pinned tag): google3 `Thread` with
`Run()`/`Start()`/`Join()`, named threads (prefix + "/PID", thread.h:108-119),
`thread::Options` (stack size, joinable, FIFO scheduling, nice,
gloop/thread/thread_options.h:70); `ClosureThread`/`MemberThread`
(thread.h:422-472); `PeriodicThread` (thread.h:322-414); `StartDetachedThread`
(thread.h:485-489); process-wide enumeration and stack dumps (`Thread_ForEach`
:566-570, `Thread_DumpStacks` :643, `Thread_ProcessStackTraces` :750-753);
`thread::Note`s (:820-838). Its own doc: "Thread should be used instead of
std::thread, which is banned" (thread.h:22-24). Neighbours: `ThreadPool` with
`Schedule`/`ScheduleAt(absl::Time when, ...)`
(gloop/thread/threadpool.h:178-182), `PeriodicClosure`
(gloop/thread/periodicclosure.h:21-30), `executor`, `thread_manager`, `Fiber`
("supports cancellations, deadlines", gloop/thread/fiber/fiber.h:21,44-51).

**What the rules forbid, with both quotes:**
- Timers -- rule: "No timers in the codebase (russ, 2026-10-09: 'Timers are
  inherently brittle.'): wait on the event" (docs/rules/index-code.md;
  docs/rules/style/no-timers.md, timeouts only "where the thing waited for
  cannot signal", each an `allow` line). gloop:
  `ScheduleAt(absl::Time when, ...)` (threadpool.h:179-180); `PeriodicClosure`
  "periodically call the given closure" (periodicclosure.h:21-30);
  `CancellableSleepFor(absl::Duration)` (gloop/thread/fiber/sleep.h:35-36);
  `SleepUntil(deadline, task)` (gloop/util/task/sleep.h:34);
  `gloop/base/timer.h:20-24`; and `watchdog.cc` + `timedcall.cc` are compiled
  into `//gloop/thread:thread` with `//gloop/base:timer` in deps
  (gloop/thread/BUILD:238-239,282).
- Detached threads -- `StartDetachedThread` (thread.h:477-489;
  thread.cc:1725,1734): self-deleting, unjoinable, uncancellable. Our shipped
  binary: "ban pthread_create | single-threaded by design (one allowed when
  the notifier thread arrives)" (tools/banned_symbols.txt, stated at
  dcfs/backing_door.cc); the design
  that does own threads is fixed future work: "dcfs becomes multi-threaded, with
  a worker pool ... A worker thread will need its own umask, through
  `unshare(CLONE_FS)`" (docs/design.md), cancellation as per-request
  tokens over io_uring (docs/design.md, which also lists the four ops that
  have no io_uring form and would run on a worker thread). "No thread, and
  nothing runs while dcfs is idle"
  (docs/rules/design/design-cancellation.md).
- Sleep + retry loop in thread creation -- "we wrap pthread_create in a
  retry loop when it returns EAGAIN, with successively longer backoffs", 20
  retries, `absl::SleepFor(100 ms + 1000 ms.i)` (gloop/thread/thread.cc:550-565)
  vs "No retry loops (russ, 2026-10-10: 'if you think one is necessary, come to
  me')" (docs/rules/index-code.md) and the sleep bans
  (docs/rules/style/no-timers.md).
- Intentional crashes -- `ABSL_RAW_LOG(FATAL, "pthread_create ...")` twice
  (gloop/thread/thread.cc:569-586) vs "No intentional crashes: no `CHECK`,
  `LOG(FATAL)` or `abort()` in production" (docs/rules/index-code.md).
- Neighbour: gloop/util/os/core/syscalls.h:21-40 auto-retries EINTR; that is
  no conflict if it restarts only EINTR with the caller not cancelled
  (UNVERIFIED), the kernel-asked restart `not-retry-loops` excuses (see the
  `dcfs::syscalls::*` entry of section 1 for the open point).

**Verdict:** what thread.h adds is either shaped differently from our future
worker pool (CLONE_FS + io_uring, docs/design.md) or forbidden outright
(timers, detached threads, sleeps, FATAL). Adopting the header drags the whole
`:thread` target -- watchdog, timedcall, threadpool, gloop's flags, tracing,
`-ldl`, `@tcmalloc//tcmalloc:malloc_extension` (gloop/thread/BUILD:223-329). No
slice of it is usable today.

## 3. Dependencies

gloop's non-dev `bazel_dep`s at 20260708.rc1
(bcr.bazel.build/modules/gloop/20260708.rc1/MODULE.bazel:7-18): abseil-cpp
20260107.1, protobuf 35.0, tcmalloc 0.0.0-20250927-12f2552, platforms,
bazel_skylib, rules_license, rules_cc 0.2.16, rules_shell, googletest, zlib
1.3.2, boringssl 0.20260413.0, re2 2025-11-05.bcr.1. Dev-only ("not
needed for users of Gloop", :23): google_benchmark, numactl, gloop_examples,
fuzztest, rules_swift, brotli, aspect_bazel_lib, aspect_rules_esbuild, snappy,
highwayhash (:25-83). Its `git_override`s of abseil/tcmalloc (:33-45) are inert
when gloop is a dependency: the BCR patch only stamps the version
(.../modules/gloop/20260708.rc1/patches/module_dot_bazel.patch), and overrides
apply only to the root module.

| gloop target | pulls | evidence |
|---|---|---|
| `gloop/util/status:status` | **full protobuf runtime** (`@protobuf`, any/message_set/codes/status protos) | gloop/util/status/BUILD:191-216 |
| `:errno_mapping`, `:posixerrorspace`, `:status_builder`, `:status_macros`, `:ret_check`, `:log` | all on `:status` -> protobuf | gloop/util/status/BUILD:70-83,100-114,131-151,258-286,325-335 (`:log` depends on `:status_builder`, which reaches `:status`; `:status_macros` is at 351-365) |
| `gloop/util/os/core:syscalls` | **only** `//gloop/base/scheduling` + absl/strings | gloop/util/os/core/BUILD, `syscalls` target |
| `gloop/util/os/core:cpu_set` | protobuf_lite | gloop/util/os/core/BUILD:63-74 |
| `gloop/util/process:process` | `:status` (->protobuf), `linux_syscall_support`, `util/hash`, gloop flags | gloop/util/process/BUILD:61-100 |
| `gloop/thread:thread` | **tcmalloc `malloc_extension`**, `//gloop/base:timer`, tracing, watchdog/timedcall/threadpool, `-ldl` | gloop/thread/BUILD:223-329 (:323, :282, :238-239, :250-252) |
| `gloop/thread/fiber` | protobuf (`fiber.proto`) | gloop/thread/fiber/BUILD:81,166,221,416-423 |
| re2 users | `regexp_flag`, `util/sysinfo/topology`; `gloop/strings:string_view_utils` and `util/symbolize` only in their tests (checked) | gloop/util/regexp/re2/BUILD:25-34; topology/BUILD:67 (target name not checked) |
| zlib user | `util/symbolize` | gloop/util/symbolize/BUILD:111 |
| tcmalloc users | `thread:thread`, `util/gtl:unique_array`, `util/symbolize` | thread/BUILD:323; gtl/BUILD:682; symbolize/BUILD:205,300 |
| boringssl user | `gloop/tools:filewrapper_impl` only -- a build-time host tool | gloop/tools/BUILD:38 |

Against docs/rules/style/one-copy-of-each-library.md ("at most one copy of any
library", russ 2026-10-24) and tools/repo_shape_libraries.txt: gloop is already
a linked module (the row `module:gloop`). The new linkage a swap creates is the
point: protobuf is "linked into test binaries only" per docs/licenses.md, though
tools/repo_shape_libraries.txt says "linked by the tools and their tests" -- any
gloop status helper links the full runtime into `//dcfs:main` (the biggest cost,
sitting under exactly the helpers russ named); re2 is already linked by the
tools (the row `module:re2`) and would ride into dcfs via
symbolize/topology/regexp_flag/string_view_utils; zlib is already linked by the
tools (the row `module:zlib`) with its exception row
(tools/repo_shape_one_copy.txt, `module:zlib repository:tcl`, F360) and gloop's
only zlib user is symbolize -- no new copy; tcmalloc (the row `module:tcmalloc`)
and boringssl (the row `module:boringssl`) are today outside/unverified and
would move to linked if thread/unique_array/symbolize or cc_embed_data are
adopted. Small-target advice: the only genuinely small gloop target is
`gloop/util/os/core:syscalls`, and even that restarts on EINTR, as the
restarts in `dcfs/` do: the `waitpid` loop in
dcfs/subprocess.cc:RunProgram, `SessionLoop::ServeNext` and
`TraceRecorder::WriteLine`. No conflict if it restarts only EINTR
with the caller not cancelled (UNVERIFIED; `not-retry-loops`). Also, all
but three gloop headers include `gloop/enforce_gloop_support.h`, which `#error`s
without Clang >= 21, C++20, Linux x86-64/ARM64, kernel >= 6.6, libc++ >= 21,
glibc >= 2.39, `-funsigned-char` (`static_assert((char)-1 > 0)`, :100-101) and
`-fno-exceptions` (:103-105); our toolchain is clang 22/libc++/C++20
(MODULE.bazel), and `.bazelrc` sets `-fno-exceptions` for target and host C++
builds (row F471, dated 2026-11-03, open), but nothing
in .bazelrc, user.bazelrc or dcfs/BUILD.bazel copts sets `-funsigned-char`
(grep) -- any gloop include needs that one new copt (today's compile result:
UNVERIFIED, not built).

## 4. Release

Tags (git ls-remote, live): `20260708.rc1` (= tip of branch `20260708.x` --
the rc line never got a final), `20260828.rc1`-`rc4`, `20260828.0`
(final), `20261006.rc1`, `20261006.0` (final, newest). GitHub Releases
page content: UNVERIFIED (API 403). BCR versions (metadata.json:14-21): exactly
those six, none yanked -- so two finals are available.

Differences rc -> finals (BCR MODULE.bazel diffs + tree diffs against extracted
20261006.0): abseil-cpp -> 20260817.0 (exactly our pin), protobuf ->
36.0.bcr.1, tcmalloc bumped, platforms 1.1.0, rules_cc 0.2.18; new non-dev
deps googleapis + grpc 1.80.0 ("grpc provides Starlark rules for compiling
StatusProto related code"), with `gloop/util/status:status` gaining
`@googleapis//google/rpc:status_cc_proto` (20261006.0
gloop/util/status/BUILD:216); grpc itself is referenced by no gloop BUILD/bzl
(grep) -- resolved, apparently unused. Real code churn, not stamps: 10
util/status and 46 gloop/thread files differ (plus 8 present on one side only;
counted with diff -rq against the hash-verified BCR assets) rc->20261006.0;
`dynamic_threadpool` removed; `posixerrorspace.h`/`.cc` byte-identical.

**Recommendation: build nothing on 20260708.rc1; when a slice adopts gloop, move
the pin to `20261006.0` (or at minimum `20260828.0`) in the same change.**
Reasons: (a) the rc line was never finalized -- its branch tip is the tag; (b)
the finals are built against exactly our abseil-cpp 20260817.0 while the rc was
built against a patched abseil fork commit; (c) rc pins sit oddly with our OSV
story (README.md:dependency-vulnerability-scanning-osv-scanner). Keeping the rc
is defensible only while gloop stays the
inert transitive dep it is today. One caveat, UNVERIFIED without a build:
whether abseil's visibility grant ("so that we can give visibility into Abseil
internals", abseil MODULE.bazel) still holds when gloop resolves above
abseil's pinned version. Alternative if googleapis/grpc are unwanted:
`20260828.0` -- first final, same abseil pin, older status/thread code.

## Summary table

| our helper | gloop equivalent | identical? | flag |
|---|---|---|---|
| ErrnoToStatus (dcfs/status.h) | PosixErrorToStatus (gloop/util/status/posixerrorspace.h:62) | no (payload vs error-space code) | project-specific meaning: backing's answer vs dcfs's own (docs/design.md); links protobuf into the daemon |
| ProducedErrnoToStatus / ProducedByDcfs / MarkProducedByDcfs | none | -- | the produced/observed distinction has no gloop carrier; keep |
| StatusToErrno / GetErrnoFromStatus / name mapping | none (gloop/util/status/errno_mapping.h maps to canonical code and discards the number) | no | 189-call-site rewrite (127 + 40 + 22, the table above) for no gain; protobuf dep via `:status` |
| RET_CHECK family (dcfs/ret_check.h) | gloop RET_CHECK family (gloop/util/status/ret_check.h:38-39,50-53) | purpose yes, behaviour no (ERROR log w/ stack trace, FATAL flag) | rule conflict (docs/rules/style/no-intentional-crashes.md) + protobuf dep; keep ours |
| CONCAT (dcfs/concat.h) | none | -- | none |
| FixedString (dcfs/fixed_string.h) | none | -- | none |
| RunProgram / ReadAll (dcfs/subprocess.h) | gloop/util/process:process | no | dep cost (protobuf, util/hash) + raw-syscall rule conflict; 16 include files |
| FileDescriptor / DirFd / BorrowedFd (dcfs/fd.h) | none (no RAII fd owner in gloop) | -- | 128 include files; nothing to gain |
| InstanceLock (dcfs/instance_lock.h) | none (bare flock wrapper) | -- | flock golden-list rule conflict (docs/rules/style/flock-gate.md) |
| SyslogSink (dcfs/syslog_sink.h) | none (startup-flag stub) | -- | none |
| dcfs/syscalls*.h | gloop/util/os/core:syscalls | no -- auto-retries EINTR | no conflict if it restarts only EINTR with the caller not cancelled (UNVERIFIED; `not-retry-loops`, see section 1); otherwise the cheapest gloop target |
| EscapeBytes (dcfs/escape.h) | CEscape family (`absl::CEscape` and gloop/strings/escaping.h:357-411) | no (octal vs \xNN) | names-are-bytes log format + exact inverse (docs/rules/style/names-are-bytes.md) |
| ParseProcStatus (dcfs/proc_status.h) | gloop/base/auxiliary/parsed_process_stat.h | no (/proc/stat != /status credentials) | none |
| (wanted) gloop/thread/thread.h | -- | -- | rule conflicts: timers (gloop/thread/threadpool.h:179, gloop/thread/periodicclosure.h:21, gloop/thread/fiber/sleep.h:35, gloop/base/timer.h), detached threads (gloop/thread/thread.h:485), sleep+retry (gloop/thread/thread.cc:550-565), FATAL (gloop/thread/thread.cc:569-586); pthread_create banned in production (tools/banned_symbols.txt); tcmalloc+timer+tracing dep cost |
| (any gloop header) | -- | -- | build-matrix gate: -fno-exceptions, -funsigned-char, clang>=21, libc++>=21, glibc>=2.39, kernel>=6.6 (enforce_gloop_support.h:31-105); our config sets -fno-exceptions (.bazelrc, F471) but not -funsigned-char |
