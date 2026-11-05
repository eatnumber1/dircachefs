# p2-s3c-client.md

Verbatim copy of a live brief.

```text
You are the worker for step P2-S3c: the spool client of the lane-containment merge spool.
Lane: $REPO/lanes/lane-4, branch p2-spool-client (from main). Start EVERY shell
command with `cd $REPO/lanes/lane-4 || exit 1;`; never mix `&&` and `;` across a
cd. Foreground commands. Never push.
SHELL RULES: your Bash tool may refuse (and end your run on) grep/cat/head/ls pipelines, commands
naming ~/.cache/bazel or bazel-*, process listings, `pgrep -f`, or `bazel ... | tail` in a chain.
Use Read, Grep, Glob. Evidence at test time: `python3 -I tools/agents/bazel_gate.py bazel test --test_output=errors TARGET >| .review/NAME.log 2>&1`. Every Bazel command through
`python3 -I tools/agents/bazel_gate.py bazel ...`. No new shell scripts, no new Python. Commit after
each step: subjects `agents: spool: ...` (72 columns, body lines 72), trailer
[Sensitive or blind-key reference omitted.]
everything you need is under the lane.

Read first: AGENTS.md, docs/rules/index-code.md, docs/rules/index-tests.md,
docs/plan/notes/lane-containment-deploy-2026-10-31.md section 8a (the spool), the merged libraries
tools/agents/atomic_file.{h,cc} and spool_protocol.{h,cc}, spool.proto, their tests and BUILD targets
(copy their style: tests are `qemu_cc_test`s), tools/agents/foreman_wait.{h,cc} (how this directory
waits on inotify without polling), dcfs/syscalls.h (inotify_init1, inotify_add_watch, read, poll).

WHAT: a library `//tools/agents:spool_client` (spool_client.h/.cc, namespace dcfs::spool) and a
command `spool_request` (spool_request_main.cc, cc_binary) for a foreman turn inside the sandbox
(the spool directory is bound: incoming/ read-write, answers/ read-only):
  1. In spool_protocol (add, with tests first): `std::string RequestJson(const SpoolRequest &)` and
     `absl::StatusOr<SpoolAnswer> ParseAnswer(std::string_view json)` (strict parse as ParseRequest:
     legacy nonconformant behaviour off, unknown key refused, verdict granted or refused, id valid,
     reason and output_tail strings; text at most 64 KiB). RequestJson(ParseRequest(x)) round-trips.
  2. class SpoolClient(spool_dir, Clock/pid source behind a small interface so tests are exact):
     `absl::StatusOr<std::string> Submit(SpoolRequest request)`: validates it (ParseRequest of its
     own JSON), picks the id `<unix ns>-<pid>-<counter>` (counter per client, from 0) and writes
     `incoming/ID.json` with WriteFileAtomically (mode 0644). Refuses an invalid request without
     writing anything. `absl::StatusOr<SpoolAnswer> Await(std::string_view id)`: waits for
     `answers/ID.json` WITHOUT polling: add an inotify watch on answers/ (IN_MOVED_TO | IN_CREATE),
     THEN check whether the file already exists (so no answer is missed between), read it
     (ReadFileContents), parse it (ParseAnswer), refuse an answer whose id differs from the
     requested one. The wait ends only on the answer; an `Await` with an optional deadline is NOT
     wanted (a timeout is not a verdict). inotify read events are handled with a read loop and no
     sleeps. A directory that does not exist is NotFound.
  3. The command: `spool_request --spool=DIR --kind=KIND --lane=N --branch=B [--name=NAME]` submits,
     waits, prints the answer's reason and output_tail on stdout, and exits 0 when granted, 1
     when refused, 2 on usage or an I/O error. Flags with absl::Flag as the other mains of this
     directory (see lane_sandbox_main.cc). `--kind=check` runs merge_lane --check, `merge` the
     merge, `keep_ref` the keep-ref fetch (the runner does it).
TEST FIRST: commit the new tests and BUILD targets alone first (a red run captured under .review/),
then the code. Tests (qemu_cc_test, in a guest, directories under /tmp): Submit writes exactly the
file and no temp file is left; ids are `<ns>-<pid>-0`, `-1`...; an invalid request writes nothing;
Await returns an answer that was already there; Await returns an answer written LATER by a second
thread (the runner's side, using WriteFileAtomically into answers/; no sleeps: the thread starts
after the main thread blocks is NOT needed, test both orders by writing before and from a thread
after a std::promise says the watch is set if you expose such a hook, else only a loop-free
single-thread test plus a thread test whose result must not depend on timing); an answer with a
different id is refused; a malformed answer file is refused with the parse error; a missing
answers/ directory is NotFound; ParseAnswer/RequestJson table tests with EVERY refusal and
boundary. The command: a test running spool_request against a fake runner thread in a guest.
COVERAGE: the diff-coverage check fails any changed line or branch with no hit, so every branch
(each error return, each `= default`, each override, a virtual destructor destroyed through its
base) needs a test or a justified row in docs/coverage.md "Exempt changed lines"; style checks:
named constants (no magic numbers), non-const locals, include what you use, direct deps in BUILD,
`#include <signal.h>`-style macro headers need `// NOLINTNEXTLINE(modernize-deprecated-headers)`.
When done run `python3 -I tools/agents/bazel_gate.py bazel test //tools/agents:spool_client_test //tools/agents:spool_protocol_test //tools:format_test //tools:style_checks_test //tools:repo_shape_test --test_output=errors`
(`bazel run //tools:format` if format_test fails; style_checks_test lists its findings in the test
log: read it). Keep logs under .review/. Finish with `Delegated:` (none unless you delegated), the
commits, the evidence file names, and JOB-COMPLETE.
```
