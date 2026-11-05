# tracing handoff

Owner: Floyd.

Snapshot imported for cold boot on 2026-11-04. Historical
instructions below yield to the current effort index and
repository rules. Local runtime files remain a cache.

# foreman-10 handoff (kernel tracing for validation), 2026-10-31
Lane: $REPO/lanes/lane-5 (was on stale wip-25.186b; main's docs absent there;
branch from main tip before writing).
Scratch: $LOCAL_CACHE/f10/apk (Alpine linux-virt 6.18.59-r0 apk extracted;
config at boot/config-6.18.59-0-virt).
## Pin
third_party/linux/README.md: Alpine v3.24 linux-virt, series 6.18, patch floats.
Source cited at tag v6.18 in ~/Sources/linux (only v6.18 tag present locally).
## Config facts (6.18.59-0-virt)
YES: TRACING EVENT_TRACING FTRACE FTRACE_SYSCALLS TRACEPOINTS KPROBES
KPROBE_EVENTS UPROBE_EVENTS BPF_SYSCALL BPF_EVENTS BPF_JIT PROBE_EVENTS_BTF_ARGS
DEBUG_INFO_BTF(+MODULES) TRACE_CLOCK SCHEDSTATS MODULES MODVERSIONS
MODULE_SIG(not FORCE) FUSE_FS=m EXT4/JBD2/XFS/BTRFS=m BLK_DEBUG_FS
NO: FUNCTION_TRACER TRACER_SNAPSHOT BLK_DEV_IO_TRACE HIST_TRIGGERS SYNTH_EVENTS
USER_EVENTS BOOTTIME_TRACING LOCKDEP(only SUPPORT) XFS_DEBUG BTRFS_DEBUG
Alpine v3.24 has lttng-ust(+tools) but NO lttng-modules/lttng-tools in APKINDEX
scan -> kernel side needs own build (out-of-tree).
## Tracepoints at v6.18
fuse: fs/fuse/fuse_trace.h only fuse_request_send(:80) / fuse_request_end(:104):
connection,unique,opcode,len (+error on end). No nodeid/name. send fires at
unique assignment (dev.c:380,390), end dev.c:467.
vfs/namei: NO trace_ in fs/namei.c, dcache.c; lock_rename fs/namei.c:3357,
unlock_rename :3411 (kprobe-able, BTF args).
lock:contention_begin (rwsem.c:1066,1153) exists w/o lockdep.
block: include/trace/events/block.h (rq_issue/complete/bio_queue..); jbd2.h
(start_commit, commit_logging, end_commit...); writeback.h; btrfs.h
btrfs_transaction_commit:183, btrfs_sync_file:757, btrfs_sync_fs:788;
xfs_trace.h xfs_log_force:1630; sched.h.
trace_marker: kernel/trace/trace.c TRACE_MARKER_MAX_SIZE 4096 (:7158),
tracing_mark_write :7386.
## Next
1 design note docs/plan/notes/kernel-tracing-2026-10-31.md on a branch from main
tip; 2 report to Main; 3 measure overhead in a guest (through the gate); 4
coordinate foreman-8 (closure).

## Update 2026-10-31 (late)
Branch f10-kernel-tracing-note in lane-5: 52828566 (note) + afcd20fd (apk pin
floats section). Unmerged.
Bazel QUIET WINDOW: ~/.cache/bazel moving to own fs; no Bazel until Main says
mounted. lane-5 server shut down.
Pin gap: alpine pin = branch only, no lock (alpine.bzl docstring). Proposals in
note.
zsh gotcha: $T:path is a :s modifier -> use "${T}:path" (cost me a 1.6GB git
show).
Reviews: Haiku factcheck running detached pid 2374174 out
$LOCAL_CACHE/f10/review/haiku-out (prompt haiku.txt);
then DeepSeek deciding review: foreman.py F10-kernel-tracing-decide LANE
deepseek.txt --single --read-only --backend opencode --model
deepseek/deepseek-v4-pro.
Then: apply findings, repo_shape_test (needs Bazel, after window), merge_lane
from main-tip checkout, overhead measurement, foreman-8
($LOCAL_CACHE/foreman-8.session.json).

## Update 3 (note final, awaiting Bazel)
Branch head 5a8d432c (4 commits over 0822fb4a). Haiku factcheck + DeepSeek
decide reviews done, findings applied (reports:
$LOCAL_CACHE/f10/review/{haiku,deepseek}-out/report.md). Reported to Main.
TODO after Bazel returns: repo_shape_test (bazel_gate.py bazel test
--config=fast //tools:repo_shape_test), presubmit on exact tree, merge_lane from
a checkout at main tip, record review findings (dcfs-record-review-findings
skill).
Sent foreman-8 the projection-unit question (msg $LOCAL_CACHE/f10/msg-f8.txt);
its reply comes via foreman_session to the owner's session file.
Then S1 recorder test-first + overhead measurement (needs Bazel+KVM). Style
note: commit-msg hook max 72 cols subject and body.

## Update 4
Opus deciding review (claude-cli max/opus, per Main: no purchased credit until
2026-11-02T00:00Z; DeepSeek direct was used once before that instruction, $0.18,
disclosed) -> "rework recorder": no guest watchdog/collection exists; host kills
QEMU (run-qemu.sh timeout :1008, kill -KILL :1040/:1059), guest outputs tmpfs.
Reworked note: stream own tracefs instance over virtio-console to host file.
Branch head 501d0aa9 (6 commits). Report:
$LOCAL_CACHE/f10/review/opus-out/report.md.
Still blocked on Bazel (quiet window): repo_shape_test, presubmit, merge_lane.
Record review findings (skill) at merge.
New slices: S0b recorder model (formal/flight_recorder.tla + registry row), S1
recorder (test-first: host-killed guest leaves flight.raw).
Unverified: virtio-console channel, kill -KILL host file survival,
trace_pipe_raw binary format (read QEMU docs, ring_buffer.h before S1).

## Update 5 (Bazel back, new XFS cache fs)
Rebased onto origin/main (2bd6b9f9): branch f10-kernel-tracing-note head
3cc2b546. repo_shape_test passes (gate). Full presubmit running in background in
lane-5 (.review/presubmit.log) -> writes premerge record on pass. Then: bazel
run //tools/agents:merge_lane -- --lane 5 --branch f10-kernel-tracing-note
(--check first). Rule says run from checkout at main's tip; branch doesn't touch
tools/agents so lane-5 at tip is content-identical (state this). Then record
review findings (skill), report Main. No stopped workers to restart.

## Update 6
Presubmit PASS on tree 5d0e7291a3da (record written). merge_lane --check
refused: repo_shape can't find pinned Google guides because main checkout's
output base (a5a20779...) is cold after the cache move; merge_lane runs
repo_shape in a scratch clone + main's untracked files (bazel-* symlink of
MAIN). Fix is Main's: bazel fetch --repo=@google_styleguide in main checkout.
Reported. After Main says fixed: re-run bazel_gate.py bazel run
//tools/agents:merge_lane -- --lane 5 --branch f10-kernel-tracing-note --check,
then without --check; if HEAD/tree changed, presubmit again. Then record
findings, then S0b/S1.

## Update 7
Option 2 (lockfile) withdrawn per Main; cites
docs/rules/design/kernel-pin-major-minor.md. Head a547eacf (amended; tree
changed -> premerge record for 5d0e7291a3da no longer applies: must re-run
repo_shape_test + full presubmit on the new tree, after rebase onto origin/main,
once Bazel is back and Main fetched @google_styleguide in main's output base).
Option 1 (record resolved versions + uname -r) is in S1.

## Update 8
MERGED: note (main 7c331338) and findings ledger (main 0f0faecc). foreman-8
answered (via Main): unit = one directory; per-run kernel events only for
environment assumptions; unobservable: bSeq/journal at cut, dbOpts durable
prefix, request issue order, kernel cache hits, FORGET. Matches note.
S0b on branch f10-s0b (lane-5): 4ea968fd tests (red: no spec) + 1600cc4c model
(formal/flight_recorder.tla, README-flight-recorder.md, registry row + gap). 8
TLC targets pass; repo_shape_test + spec_check_test pass. Presubmit running
(.review/presubmit.log). Opus deciding review running:
$LOCAL_CACHE/f10/review/opus-s0b-out (prompt opus-s0b.txt). After: apply
findings, merge_lane --check/merge, record findings (step label F10.2), then S1.
Commit prefix: no step number for this effort; used plan:. Ask Main for a step
id.

## Update 9
S0b on f10-s0b: model v3 3e37d646 (tests red dd3d46bb before it), findings
ledger eb020403 (F10.2 rounds 1,2). 18 TLC targets pass, repo_shape + spec_check
pass. Presubmit running -> then merge_lane --check/merge. Two Opus reviews done
(round 1: 26 findings; round 2 via in-session dcfs-reviewer agent because
foreman's claude usage meter failed twice: 'usage panel not found', needs trust
dialog in main repo; reported to Main). A third review of v3 fixes: not yet run
(optional; the round-2 fixes are direct).
foreman-8 answer: docs/plan/notes/closure-answer-to-kernel-tracing-2026-10-31.md
on subsumption-design (lane-17): unit=directory; unobservable: backing state at
cut, dbOpts prefix, kernel issue order, cache hits, FORGET.
Stopped lingering foreman procs 2401621, 2897798, 3005591 by exact PID.
Next: merge; then S1 (guest reader + host keep/delete + uname/versions record +
init handshake) test-first.

## Update 10
MERGED to main: S0b model (f65473e6..efd91c26) and S1.0 guest probe
(6652782d..838e4b36: test/qemu/guest/flight_probe_test.cc,
//test/qemu:flight_probe_test, note corrections: vfs_rename not lock_rename
(inlined into do_renameat2); counter first value is not 1 -> start marker).
Reported to Main.
Merge recipe that works: .review/f10-merge2.zsh (rebase, presubmit, merge if
main hasn't moved; retries needed when main moves). Style fixes needed for C++
in test/qemu: includes (style_fix --check=misc-include-cleaner), non-const
locals, named modes, users list dcfs/backing_syscalls_users.txt, bazel run
//tools:format.
Next S1: (1) channel probe: virtio-console (virtio-serial-device uses a
virtio-mmio slot; microvm has 4 usable, run-qemu.sh:715-722) vs second ISA UART
(isa-serial; ttyS1; needs 8250 nr_uarts>=2, check Alpine config) - measure
throughput/overhead; (2) guest reader (C++ cc_binary in initramfs), start
marker, init handshake (guest/init:390-403 finish()), (3) host keep/delete +
record package versions + uname -r at stream head. Waiting on Main's reply about
order/owner of run-qemu.sh+init changes (shell files; 'no new shell' means only
small edits).

## Update 11
MERGED: note redesign fixes (838e4b36..56b6eb4f), findings F10.3. Delta review
(in-session dcfs-reviewer) blockers fixed in note: slot budget (channel = fifth
virtio-mmio slot in nfs_test, nfs_backing_test, ~32 tests under coverage), init
wait = virtconsole (hvc, raw) + tcdrain, files by --log-name always kept,
per-CPU read events replaces id gaps, buffer_percent=0 + O_NONBLOCK last drain,
self-describing stream.
S1 slices now in note: S1.1 three red tests (port bytes incl 0x00/0x0a/0x0d
>32KiB; survive kill -KILL via --kill-on, prefix; trace_pipe_raw format on >=2
vCPUs with read events equality) + host-side check hook run by run-qemu.sh; S1.2
reader+wiring; S2..S7.
Asked Main whether anyone has run-qemu.sh / guest/init / qemu_test.bzl open;
starting with host-side hook + test (1) unless told otherwise.
Branch: f10-s1 (lane-5) at main tip; start new branch per slice from
origin/main.

## Update 12
MERGED (main 289d2927..d127898a): S1.1 test (1) channel (guest test
flight_channel_test via /dev/hvc0 raw+tcdrain, host check flight_channel_check
--qemu-args/--check, qemu_cc_test flight_check attr, run-qemu.sh --flight-check
= 1 option + 2 calls) AND pressure_probe --taskset (pinning moved to C++). Shell
ratchet: run-qemu.sh 885 code lines (list 885), long lines 59. Findings F10.4.
Numbers: KVM 300000 B in 16 ms (~18 MiB/s), TCG 67 ms (~4.4 MiB/s); UART capped
~11.5 KB/s (hw/char/serial.c:180-185).
Next: S1.1 test (2) survival: guest writes pattern, tcdrain, prints marker; host
kills QEMU via --kill-on at marker; file = whole pattern; file name from
--log-name (power-cut boots). Needs hook in kill-on branch of run-qemu.sh (exits
at ~line 1118 before the check) => maybe ~10 shell lines; ratchet leaves 2:
shrink another chunk first (ideas: load_report/result glue; scsi disk loop;
make_image). Test (3): trace_pipe_raw decoder on >=2 vCPUs.
Merge recipe: .review/f10-merge3.zsh (remaps ledger hash after rebase;
presubmit; merge if main unmoved).
Presubmit extras beyond fast tier: cov_objects_test pins coverage_data([":" +
bin_name] + dcfs_label + cov_objects); raw_syscalls_test (no absl::Now: use
syscalls::clock_gettime); no shebang string literals in tests; run
//tools:style_fix --check=... for include-cleaner/math-parentheses; update
dcfs/backing_syscalls_users.txt for new qemu_cc_test bins.

## Update 13
MERGED (main 909247a8..b258a4a3): S1.1 test (2) survival
(flight_channel_kill_test; kill_on attr; flight_check function shared
kill/normal; shell 884; findings F10.5; control run by hand). Earlier: a22ba33a
KVM-only (TCG test removed). Review corrected: tcdrain not shown to wait (write
synchronous on console port); note/test comments fixed.
Deferred S1.2: checked-in test of flight-check verdict (fake QEMU + failing
stub).
Next: S1.1 test (3): decoder of trace_pipe_raw on >=2 vCPUs (read
include/linux/ring_buffer.h page layout, ftrace.rst trace_pipe_raw,
events/header_page, per-event format files; frame pages with CPU+len; read
events == decoded; dropped 0). qemu_cc_test cpus param? (qemu_cc_test has no
cpus arg: check; qemu_test has cpus=). Then S1.2 reader/init wait/version
record/refusal >4 slots/flight_check verdict test.
Merge script: .review/f10-merge3.zsh (SUBJ grep 'survival wired, review fixes'
for hash remap; edit for next slice); ledger is append-only: on rebase conflict
keep both sides.

## Update 14
Dispatched read-only survey (foreman.py, agy gemini-4-argon-high via model_chain
pick dcfs-researcher; NO --role flag exists): trace_pipe_raw binary format at
v6.18.59 for test (3) decoder. pid 4038462, out
$LOCAL_CACHE/f10/review/survey-rb-out (report.md), prompt survey-rb.txt. Its
completion notice resumes the owner's session. VERIFY every cited line by
reading git -C $LOCAL_CACHE/f10/stable show "v6.18.59:file" before relying on
it. Then write decoder + test (3) test-first (>=2 vCPUs: qemu_cc_test has no
cpus param yet -> check qemu_test cpus / add).
Merge recipe unchanged: .review/f10-merge3.zsh (one command: rebase, presubmit,
merge if unmoved); on ledger conflict keep both.

## Update 15 (rules)
.review/f10-merge*.zsh DELETED (no new shell, even scratch). Merge = one plain
&& background Bash call, no retry/only-if-unmoved logic:
  cd $REPO/lanes/lane-5 || exit 1; python3 -the owner tools/agents/bazel_gate.py
bazel test --config=presubmit //... >| .review/presubmit.log 2>&1 && python3
-the owner tools/agents/bazel_gate.py bazel run //tools/agents:merge_lane --
--lane 5 --branch BRANCH --check >| .review/merge-check.log 2>&1 && python3 -the
owner tools/agents/bazel_gate.py bazel run //tools/agents:merge_lane -- --lane 5
--branch BRANCH >| .review/merge.log 2>&1
A merge_lane --check refusal (stale tree) = the owner's cue to rebase next turn.
Ledger hashes: remap by hand after a rebase; ledger conflicts: keep both sides.
Deciding reviews: model_chain.py pick dcfs-reviewer -> foreman.py
(agy/claude-opus-5-5-high), not in-session agents. Survey: pick survey (yubaba)
/ researcher (agy argon).
No --role flag. Never use Bazel holds/stale broadcasts.

## Update 16
Branch f10-s13 (lane-5): 17aa7924 decoder tests red (stub) + 2536eef6 decoder
(test/qemu/flight_decoder.{h,cc}, flight_decoder_test host unit tests; 12 cases
all pass; style/ratchets pass). Survey (agy argon) verified against
ring_buffer.c lines read (struct layout, RB_MISSED_MASK=(3<<30), type_len
lengths, read path full=0, memset tail) - consistent; real-kernel validation =
guest test (3).
Deciding review of the decoder dispatched: foreman pid 4117317, entry
max/claude-opus-5-5#high (pick skipped agy opus), out
$LOCAL_CACHE/f10/review/dec-review-out. Completion notice resumes me. Read
report.md, verify findings, fix, then merge as ONE background && command
(presubmit -> merge_lane --check -> merge; no retry logic).
Next: guest test (3): qemu_cc_test needs cpus attr (pass --cpus N, tag cpu:N;
run-qemu.sh --cpus exists, unit SMP overridden by CPUS_OVERRIDE); no
sched_setaffinity wrapper -> use >=2 concurrent writer threads (check
std::thread allowed / dcfs thread helper) each writing known trace_marker
payloads via an instance; read per_cpu/cpuN/trace_pipe_raw with O_NONBLOCK
4096-byte reads until EAGAIN after tracing_on=0; decode; assert payloads per
writer complete+in order, merged-by-timestamp order is consistent, per-CPU
decoded data events == stats 'read events' delta, dropped events 0
(overwrite=0). Extract tracefs helpers
(Write/Path/EnsureTracefs/NewInstance/RemoveInstance) from flight_probe_test.cc
into a shared header first (reuse).

Update 17 (2026-11-01): decoder slice merged (f39d63ca). F334-F338 followups
queued. f10-s14 on Yubaba (cpus attr only, pid 504096, out
$LOCAL_CACHE/f10/s14a-out) after NVIDIA GLM timed out. Yubaba survey for S2 at
$LOCAL_CACHE/foreman-11/f10y1/report.md (events::Request built only in
dcfs/fuse_ops.cc; header read only OpcodeOf in session_loop.cc:35-37). Rules:
free routes first; docs/nit-only reviews merge without another round; no Agent
tool; short turns.

Update 18 (2026-11-01): F182-F185 (model-to-code validation, F185 = steps 4 and
6 crash at every model step) are the owner's, queued behind kernel tracing (F182
first). cpus attr slice (f10-s14: c2bccc66b red, ca8e76084-ish green) in merge:
log $LOCAL_CACHE/f10/merge-cpus2.log (first attempt raced main; rebased). Next
slice after merge: tracefs helper extraction + flight_pages_test, worker
agy/gemini-3.8-flash-high.
Update 19: F265, F292 also the owner's (model follow-ups; models without
*Trace.tla), after F182-F185.

## PAUSED 2026-11-01 (russ via Main) until 2026-11-06T08:00Z. START NO NEW RUNS,
MERGES OR REVIEWS before then.
State on resume:
- Merged: S0 note, S0b model (formal/flight_recorder.tla), S1.0 probe test, S1.1
channel+survival tests, decoder (f39d63ca), cpus attr (dece9660).
- IN FLIGHT at pause: foreman run F10.8 (pid 1032259, agy gemini-3.8-flash-high,
out $LOCAL_CACHE/f10/s15-out) on branch f10-s15 in lane-5: tracefs helper
extraction (test/qemu/guest/tracefs.{h,cc}) + flight_pages_test. At pause the
lane tree is UNCOMMITTED (worker editing). FIRST STEP ON RESUME: read
s15-out/summary.md; if the tree is still dirty, check git status in lane-5,
finish or keep-ref (git branch keep/f10-s15-wip after committing WIP); then
review the diff myself, red evidence for flight_pages_test, style checks,
free-route review (nit/docs-only fixes merge without another round), merge via
one && command.
- Not started: S1.2 (guest reader, init wait, slot budget decision with numbers
to Main first, flight-check verdict tests, file naming, trace spec), S2 (unique
in events::Request; survey $LOCAL_CACHE/foreman-11/f10y1/report.md: built only
in dcfs/fuse_ops.cc, header read only OpcodeOf session_loop.cc:35-37), S3, S4,
S6, S7.
- Rows the owner's: F334-F338 (kernel tracing slices), F182-F185 (model-to-code
validation; F182 first), F265, F292. Close each when its work merges. f10y2
drift pass (Yubaba) result may be at $LOCAL_CACHE/foreman-11/.
- Rules: free routes first (pick), no Agent tool, Opus only for
protocol/model/concurrency/guard, short turns, one && merge command, no new
shell.

Update 20 (paused): F10.8 finished "done": branch f10-s15 (also keep-ref
keep/f10-s15) has two commits, UNREVIEWED and UNMERGED, tree clean: b749084fd
extract guest tracefs helpers, 6aa5d174f guest test of page decoder (base
706aebafe; rebase on main on resume). On resume: read s15-out/summary.md, check
the red evidence of flight_pages_test (the worker was asked to show it red
first; verify it did), run style checks, review diff, merge; close F334.

## Update 21 (2026-11-04)
- f10-s2 (S2a, request unique) LANDED on main at 839bed64 (7 commits).
- F220 note DROPPED (Lamport 2026-11-04): cause fixed by 17a73597, f10-s2 landed
clean. Evidence kept, do not delete:
  branch f10-f220 (lane-8, commit rebased on main, style round 3 FIX, unmerged);
  $LOCAL_CACHE/foreman-10/f220-oops/ (README.md, land-f10-s2*.log); style
reports $LOCAL_CACHE/f10/f220-style*-out/.
- f10-s15 (lane-5): WIP commit 6a99a1cab holds partial style fixes from cut-off
glm runs. Remaining: finish findings S1-S4, N1-N6
  (.review/s15-style-report.md, brief .review/s15-fix-brief.md), build+test,
style round 2, record verdicts, rebase, land.
  Route: glm when its window opens (Lamport sends the time), else Haiku write
from 02:41Z with his go. Always full lane path as lane arg.
- Land lessons: land refuses Reviewed-By trailers on non-tip commits (strip with
filter-branch msg-filter); a NITS verdict needs a MERGE
  record on the reviewed tree first, then NITS-FIXED --reviewed; diff coverage
rejects untaken branches in changed lines.
