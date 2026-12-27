# Deploying lane containment (P2): the launcher, one writer of main

Author: foreman-9, 2026-10-31. Status (2026-11-02): slices 1 (model), 2a
(dashboard) and the runner core of slice 3 (3a `atomic_file`, 3b
`spool_protocol`, 3d `spool_runner`; the 3c client is not in the tree) merged;
slice 4 (the wrap) built and on by default (its last commit); 3e, 5 and 6
not yet. Order of work: this note to Main, then the model
(section 6), then red tests, then code. It extends
[lane-containment-model-2026-10-30.md](lane-containment-model-2026-10-30.md),
which designed the sandbox (the launcher, `lane_sandbox.cc`, exists and is
tested); what is missing is that nothing runs inside it.

## 1. Intent, and the costs russ named

Intent (P2, `docs/plan/problems.md`): a foreman writes its own checkout and no
other; main and the other lanes are read-only to it; it has a private `/tmp`
and its own PID namespace; the gate slots stay shared and metered.

russ, 2026-10-31: "Go ahead with (a). I'd prefer mechanization in this part to
keep main clean and healthy." Costs named: a foreman's stray command dirtied the
main checkout (F293 now detects it before and after a run; it does not prevent
it); about 90 orphaned loops (2026-10-07); no per-step worktrees (warm Bazel
caches per persistent lane).

## 2. Requirements

R1. Every process a foreman starts for a worker or a review runs inside the
launcher. No code path launches an agent CLI outside it, and none falls back to
running outside when the launcher refuses (`Exec` already never falls back).
R2. A foreman's own session turns run inside it too.
R3. Inside, the main checkout, its `.git` and every other lane are read-only
(`EROFS`), not hidden: today `lane_sandbox.cc` hides HOME under a tmpfs, so they
are invisible. A foreman reads main (`git log main`, the plan, the inputs of
`merge_lane --check`); invisible fails R3 and breaks reads.
R4. Exactly one actor writes main, outside every sandbox, and it does only
requests of a closed set, each validated, each answered.
R5. A request is answered whether it is granted or refused, even when the
requester died, the runner crashed and restarted, or the request is malformed.
R6. A refused request leaves the main repository byte for byte as it was:
no object, no FETCH_HEAD, no ref, no working-tree file. `merge_lane` today
fetches the branch into main before its gates (`merge_lane.py:541-544`), so it
cannot be run against main itself (section 5.4).
R7. What the agent CLIs need stays writable: their config and session dirs, the
run's `--out` dir, the dashboard directory (ledger and lane state, outside
main). Not `~/.cache/dcfs` as a whole: it holds the merge spool (section 8,
item 7).
R8. The existing detection (F293) stays: a sandbox defect then shows as an
alarm, not as dirt.
R9. A check that cannot decide gives no answer
(`docs/rules/process/fail-no-answer.md`): an unreadable request, a lane the
runner cannot resolve, a `merge_lane` that did not run are refusals, never a
grant.

## 3. The production path, end to end

1. `foreman.py` builds the CLI command (claude, agy, opencode) for a worker,
   a fix round or a review. All five launches go through `start_child`
   (`foreman.py:2184`, called at 2297, 2619, 2785, 3058, 3165). Step: wrap the
   argv in `lane_sandbox_launcher --lane=L [flags] --` there, and nowhere else.
   The launcher `execv`s bubblewrap, so the Popen's PID is the monitor and
   `killpg` and the journal keep working (`Exec` doc comment).
2. `foreman_session.py` `send()` (`subprocess.run(cmd, cwd=lane)`): the same
   wrap, with the foreman profile (section 4).
3. Inside, the agent runs git, bazel (through `bazel_gate`) and `foreman.py`
   for its own workers. Nested `foreman.py` wraps again: bubblewrap inside the
   sandbox needs a user namespace inside a user namespace. Whether the kernel
   here allows it is the first thing to test (section 8, risk 1). If it does
   not, a worker dispatched from inside a sandbox runs in the sandbox it is
   already in, and the wrap is skipped only when `DCFS_IN_LANE_SANDBOX` (set
   by the launcher) says so; absent that, it is wrapped.
4. A merge or a keep-ref: the agent writes a request to the spool (section 5);
   the runner, on the host, validates, runs, writes the answer; the agent
   reads it.
5. The runner is the only writer of main. It runs `merge_lane` from a
   checkout at main's tip (section 5.4).
6. Release: unchanged (`StopAll`, `KillEndsAll`).

## 4. The two profiles

The launcher gets new flags. Both profiles share the worker's base (lane rw,
`~/.cache/bazel` rw, disk cache rw, gate slots rw, bazelisk ro, private
`/tmp`, own PID ns, shared network).

| Bind | Worker | Foreman turn | Why |
|---|---|---|---|
| main checkout including `.git` and `lanes/` (other lanes) | ro | ro | R3; the lane rw bind is made after it |
| the run's `--out` dir | rw | rw | logs and summary |
| dashboard dir (`~/.cache/dcfs-dashboard`) | rw | rw | ledger, lane state (`foreman.py:1226`); outside main |
| the CLI's config and session dirs | rw | rw | listed per backend in section 8 |
| the request spool | none | rw | workers do not merge |
| `/dev/kvm` | via `--devices` | via `--devices` | tests run in guests |

New launcher flags: `--ro_dirs` (comma list, bound read-only at their own
path BEFORE the lane bind, so the lane's rw bind sits on top), `--rw_dirs`
(after). Same checks as the existing binds: clean absolute, exists, not showing
HOME. Existing `credential_files` stay for credentials.

An alternative for R3 kept: only hide main (today). Rejected: a foreman then
cannot read `docs/plan` or compare with main, and the task says read-only.

## 5. The one writer of main

### 5.1 What writes main today

(a) `merge_lane` (fetch of the lane's branch into main, the fast-forward, and
`dashboard_lanes` state). (b) fetching `keep-*` refs into the main repo to
preserve a branch before a lane is deleted. (c) the orchestrator (Main) makes
no commits to main (out of scope, Main 2026-10-31: the model has no actor for
it). The ledger row and lane state go to the dashboard directory, not to main.

### 5.2 Alternatives for (a) and (b)

| Alternative | Verdict |
|---|---|
| A. Spool directory the sandbox can write, one host-side runner that consumes it | Chosen. Crash-safe (rename), answerable after a restart, serial (one merge at a time, which `merge_lane`'s fast-forward assumes), nothing to authenticate beyond the directory. |
| B. A unix socket the runner listens on | Needs a connection alive across the merge (minutes, with `--check` gates); a requester that dies loses its answer; nothing is durable. Same runner, worse recovery. |
| C. `.git` of main read-write inside the sandbox, with hooks | Prevents nothing: any command writes there; hooks run in the agent's own namespace. This is the bug the model must show (`main_rw_in_sandbox`). |
| D. A push from the lane into main (`receive.denyCurrentBranch=updateInstead`) | Still gives the sandbox write access to main's `.git` to push; and refusals (`merge_lane` gates) are not hooks. Rejected. |
| E. Main's session runs every merge (today's relay) | P3 removes it: a foreman merges its own work. |
| F. The runner as a systemd user service / a cron | The spool is the interface; how the runner is kept alive is separate (section 5.5). |

### 5.3 The spool

`~/.cache/dcfs/merge-spool/` (name settled in the code step), with
`incoming/`, `work/` and `answers/`. The foreman's sandbox binds `incoming/`
rw (to submit) and `answers/` ro (to read). Bubblewrap binds each directory
separately. Only the runner writes `answers/`, so an agent cannot forge an
answer and a request cannot be overwritten by another.

Submit: create `incoming/.ID.json.tmp` (`O_CREAT|O_EXCL`: a temp that exists is
another writer's and is left alone), write it, fsync, rename it to
`incoming/ID.json` with `RENAME_NOREPLACE` (a request that exists is not
replaced), fsync the directory (the C++ foreman's inbox pattern: temp file,
fsync, rename; to be confirmed with foreman-5, section 9). ID is the client's
`<unix ns>-<pid>-<counter>` (section 8a), unique per request; a second Submit of
the same ID is an error, not a lost request. A client that crashes before the
rename leaves `.ID.json.tmp`, which nothing sweeps yet (F459).

Request kinds, a closed set:

- `merge_check` `{lane, branch}`: runs `merge_lane --check`.
- `merge` `{lane, branch}`: runs `merge_lane --check` and, if it passes, the
  merge.
- `keep_ref` `{lane, branch, name}`:
  `git -C main fetch <lane> refs/heads/<branch>:refs/heads/keep-<name>`, no
  force.

Validation (all refusals are answered with the reason, and run nothing):
lane is `lanes/lane-N`, resolved with `realpath`, below `main/lanes`, a git
repository; branch matches `[A-Za-z0-9._/-]+`, is not `main`; name matches
`[A-Za-z0-9._-]+`, `keep-NAME` must not exist; JSON is well formed with exactly
the known keys; unknown kind refused. Requests are processed in name order, one
at a time.

Answer: `answers/ID.json` `{id, verdict: granted|refused, reason, output_tail}`,
written by temp file, fsync, rename. The requester waits by an inotify watch
on `answers/`, set before its first read so that no answer is lost (an event,
not a polling loop: the runner must not leave loops behind). The wait has no
deadline of its own: the caller bounds it. `spool_request` prints the id it
submitted on standard error before it waits, so a requester that gave up or was
killed reads `answers/ID.json` by that id and does not submit again.

Runner state is the spool: on restart it first answers every `work/` entry
(a request it had taken and did not finish) from main's own state and its
durable record in `work/`: granted if its write landed; if the checked commits
are already in main but the ref is not (a crash between the publish and the
fast-forward, or between a keep-ref's fetch and its ref), it completes the
write (a retryable fast-forward, or a create-only `update-ref` from the
recorded SHA) and grants; otherwise refused with "runner restarted,
re-submit", which includes a `check` request. It never guesses that a merge
happened or did not (R9).

### 5.4 What the runner executes (decided, Main 2026-10-31)

The runner owns ONE persistent checkout at main's tip (a separate clone, never
a `git worktree` of main: a worktree shares main's object store, so its fetch
would write main), reset to it at the start of every request, and runs main's
own `merge_lane` from it with `bazel run //tools/agents:merge_lane` through
the gate (`merge_lane` is a Bazel binary: F218's gate-source self-check, the
pinned guides as data). No Python is run in the main checkout, where Bazel is
not allowed. This replaces each foreman's own main-tip merge checkout
(foreman-5's `lane-9.l15` and the like), a net saving.

The checks and the merge run against the runner's checkout, not against the
main repository: `DCFS_MAIN_REPO` names the runner's checkout, so `--check`
and the merge's fetch, gates and fast-forward all happen there and write
nothing in main. Only when the merge there has succeeded, a new step of
`merge_lane` (slice 3: `--publish`, tested first) writes the main repository
once: it checks read-only that the main checkout is clean and that no
untracked file of main is in the way, fetches the new commits from the
runner's checkout into main, and fast-forwards main's branch and tree. A
refused request therefore leaves main byte for byte as it was. A crash between
the fetch and the fast-forward leaves objects in main with no ref moved; the
restart completes the fast-forward (the gates passed), the model's
`ReachRestartCompletedMerge`. A crash inside the fast-forward's `git merge`
is not completed: it needs the operator (section 6). `merge_lane`'s
dashboard state is the dashboard directory, outside main.

### 5.5 Keeping the runner alive

Not a daemon design problem if the spool is durable: a request waits in
`incoming/` while the runner is down. `EveryRequestAnswered` holds under
fairness of the runner's steps (a crash may happen, a runner that is down for
ever is an infrastructure failure the dashboard shows by the age of the oldest
unanswered request; a failure that will not clear on restart (a
`FastForwardMain` or `KeepRef` that keeps failing because main became dirty)
is fail-stop and stops the queue until a human acts, shown by the same
oldest-request age; a requester's wait has no deadline of its own, the
caller bounds it, and a timeout is not a verdict: the caller re-checks
`answers/ID.json` by the id `spool_request` printed before it waited).
Starting it: a user systemd service (`Restart=on-failure`), not part of the repository's
Bazel build.

## 6. The model, first

In `formal/lane_containment.tla` and `LaneContainmentTrace.tla`
(`docs/rules/process/formal-model-everything.md`: the model adds actions, so
the trace spec's actions grow too):

Built (slice 1; `formal/README-lane-containment.md`, "The runner, the only
writer of main", has the state, the actions and the results): one request in
the record `rv`; actions `Submit`, `RunnerTake`, `RunnerRefuse`,
`RunnerCheck`, `RunnerFetch`, `RunnerGate`, `RunnerPublish`, `RunnerMerge`,
`RunnerKeepFetch`, `RunnerKeepRef`, `RunnerAnswer`, `RunnerCrash`,
`RunnerRestart`. A restart answers a request it had taken from main's own state
(granted if its write landed, else refused). Safety: `MainWrittenOnlyByRunner`,
`MergeOnlyAfterCheck`, `RefusedRequestLeavesMainUnchanged`,
`AnswersWrittenOnlyByRunner`. Liveness `EveryRequestAnswered`, under fairness of
the runner's steps and its restart.

Simplification (stated, Main's review): `RunnerCrash` needs a request in
flight. A crash with none, or after the answer is renamed into `answers/`, is
equivalent to stuttering, because the runner's only durable state is the spool
and its restart changes nothing for an answered request. Not covered by the
model, so claims on the code with red tests in slice 3: a restart looks at
`answers/ID.json` before acting on a `work/` entry (a crash during cleanup of an
answered request), and the runner's checkout is reset to main's tip at the
start of every request (a crash while updating it). A reset that fails (a
lock such as `index.lock` left by a git killed in that checkout) is not
cleared by the runner, which removes nothing it did not make: it stops the
queue (fail-stop) with the request unanswered, and the operator clears it.
More claims, each with a red test in slice 3: the runner's checkout is a
separate clone, never a `git worktree` of main; the fast-forward of main is
retryable after a crash before or after `git merge` ran in main, not after a
kill inside it: the fast-forward brings main's files and index to the commit
before it moves the ref, so a kill in between can leave main's tree part way
to the commit (or an `index.lock`), which the check for uncommitted changes
(or git itself) refuses on every restart
(`AMergeKilledInMainIsLeftToTheOperator` builds that state with
`git read-tree -m -u`). That is a fail-stop that needs the operator, who
finishes or undoes the merge in main, and the runner's error says so; the
runner writes no recovery of its own for it. And the restart decides that a
request was published from a durable record in `work/`, not from objects in
main (a keep-ref of the same branch puts the same objects there).

Strict R6 (Main, 2026-10-31): the runner does the fetch and every gate in its
own checkout and writes the main repository once. The model has `RunnerFetch`
and `RunnerGate` (in the runner's checkout, no write to main), `RunnerPublish`
(the checked commits fetched into main) and `RunnerMerge` (the fast-forward);
a crash between the last two is completed by the restart. `merge_lane` as it
is today is the known bug `fetch_into_main_first`.

Environment from incident history: the worker writing main (the 2026-10-05
fakeroot tree, F293's incidents); the requester dying between submit and read;
the runner crashing mid-merge; a forged answer (the sandbox cannot write
`answers/`); two requests at once; a request naming a path in main or another
lane.

Known bugs (cells, each with a control `Bug = "none"` and a flagged trace):

- `main_rw_in_sandbox`: main bound rw; `MainWrittenOnlyByRunner`.
- `merge_without_check`: `MergeOnlyAfterCheck`.
- `refused_request_writes_main`: a validation failure still fetches into main;
  `RefusedRequestLeavesMainUnchanged`.
- `restart_refuses_merged`: the restart refuses a request whose merge landed;
  `RefusedRequestLeavesMainUnchanged`.
- `restart_forgets_taken`: the restart drops a taken request;
  `EveryRequestAnswered` (temporal).
- `answers_writable`: `answers/` bound rw; `AnswersWrittenOnlyByRunner`.

Reach witnesses: a merge is granted and writes main; a request is refused with
main unchanged; a request survives a runner crash and is answered.

Trace events added: `submit`, `runner_take`, `runner_refuse`, `runner_check`,
`runner_fetch`, `runner_gate`, `runner_publish`, `runner_merge`,
`runner_keep_fetch`, `runner_keep_ref`, `runner_answer`, `runner_crash`,
`runner_restart`. The runner
emits them under `DCFS_LANE_TRACE`; real traces from it close the gap the
containment README says is open ("no code emits these events").

## 7. The check against the intent

Not the number it moves: the intent is that main changes only through the
runner's gates, whatever an agent runs. The check is (a) the model's
invariants, (b) the red tests of section 8, (c) a live probe: a worker that
`touch`es a file in the main checkout and a foreman that runs `git fetch` into
the main repo both fail with `EROFS`, run inside the real launcher in a QEMU
guest (`lane_sandbox_guest_test`'s pattern), and (d) F293's before/after check
stays as the alarm. A proxy to avoid: counting that "the launcher is used"
(`start_child` wrapped) without the read-only main bind would pass R1 and
miss R3.

## 8. Slices, each naming its step of the path

The slice ids and their state are in the table of
`docs/plan/efforts/containment/AGENTS.md`; `S3c` there is 3c here.

1. The model and trace spec of section 6, with known bugs and reach witnesses
   (step 4-5 of the path: the spool and the runner). Run first, per
   `design-from-intent.md`.
2a. `dashboard.py` stops fetching into main: red test (the collector leaves
   main's refs and `FETCH_HEAD` unchanged), then the change (path inventory
   row, section 9).
2. Red tests, then the launcher's `--ro_dirs` and `--rw_dirs` (path step 3):
   `EROFS` on a write to main and on `git fetch` into main's repo, in a guest.
3. The spool and the runner (path steps 4-5), in C++ (Main, 2026-10-31), each
   part test first and its own mergeable unit:
   3a. `atomic_file`: the atomic-write library (temp file, fsync, rename,
       fsync the directory), where both C++ tools depend on it (Main's
       ruling: foreman-5's inbox reuses it when it gets there).
   3b. `spool_protocol`: the request and the answer (JSON), their validation
       (kind; lane is a clone below `main/lanes`; branch and name are names;
       `keep-N` does not exist), pure and testable without a runner.
   3c. `spool_client`: submit a request (3a), wait for its answer by inotify
       on `answers/` (an event, not a polling loop), read it; a `spool_request`
       command for the foreman's turn.
   3d. `spool_runner`: the runner's state machine of section 6 (take, check,
       fetch and gates in the runner's checkout, publish, merge, answer;
       crash and restart), with the commands (`git`, `bazel run merge_lane`)
       behind an interface a test fakes; a guest test over a fake
       `merge_lane` and real git repositories. The publish is the runner's
       own two git steps in main (fetch the checked commits from the runner's
       checkout; fast-forward), after read-only checks that main is clean and
       no untracked file is in the way: it is not a `merge_lane --publish`,
       so `merge_lane.py` (Python) is not changed.
   3e. The runner's main and its service unit; exclusive non-blocking
       flock on the spool directory (`spool.lock`); the trace events
       (`DCFS_LANE_TRACE`); the registry row; an acceptance run in a guest
       over the real `merge_lane --check` on a scratch repository.
4. Wrap `start_child` and `foreman_session.send` (path steps 1-2), the
   `DCFS_IN_LANE_SANDBOX` rule, the per-backend dirs below; `foreman_test` red
   first: every `start_child` caller's argv starts with the launcher.
5. `merge_lane` and keep-ref clients for the foreman (a small C++
   `spool_request`, path step 4), and the doc and rule text.
6. Real traces from the runner, and the registry row
   (`tools/repo_shape_models.txt`).

Risks to test before slice 4: (1) nested bubblewrap (a worker's own nested
launch) and Bazel's own sandbox inside the user namespace; (2) per backend, the
dirs each CLI writes (claude: `~/.claude`, `~/.claude.json`; opencode:
`~/.local/share/opencode`, `~/.config/opencode`; agy: its config and
conversation dirs): found by running each CLI's `--help` and one turn under a
read-only HOME and reading the failing path, after reading each CLI's docs;
(3) a Bazel server per sandboxed run (the server dies with the PID namespace;
the output base stays warm, startup is slower).

### Risks: findings (slice 4's author, 2026-11-02)

Measured on russ's machine (kernel 6.8.0-146-generic, no
`kernel.apparmor_restrict_unprivileged_userns`, `user.max_user_namespaces`
256888), with `bazel run //tools/agents:lane_sandbox_launcher` and the pinned
bubblewrap; logs in the lane's `.review/exp*.log`, not kept.

1. Nested bubblewrap works: inside the launcher,
   `/usr/bin/bwrap --unshare-user --unshare-pid` and a second launcher
   (`bazel run` of it, from inside) both run their command. So a nested
   foreman could wrap
   again, but gains nothing: a lane that is read-only outside stays read-only
   in the nested bind (a bind keeps its source mount's read-only flag, which
   the user namespace cannot clear). The rule is therefore the note's
   fallback: a foreman inside a sandbox (`DCFS_IN_LANE_SANDBOX`, now set by
   the launcher) runs its CLIs in the sandbox it is in, and refuses a lane it
   cannot write (`access(2)`, `W_OK`), a read-only survey too (`worker_env`
   makes `.review/tmp`). A worker that delegates into another lane, as the
   foreman skill asks, is refused: that needs a launch outside (item 5).
2. Bazel inside the user namespace builds (`bazel_gate.py bazel build`,
   38 s with server start and analysis; `bazel run` of the launcher, 3 s).
   The client cannot see the host's server of the same output base (another
   PID namespace), so it starts its own; the host's server exits, and the
   next host command starts a new one (`bazel info server_pid`: 886145, then
   10 inside, then 890875). The output base's lock serializes the two, so the
   cost is a server start and a cold analysis cache per side switch, not a
   corrupt output base.
3. The directories each CLI writes, from `strace -f -Z` of `--help` and of
   one turn under `bwrap --ro-bind $HOME $HOME` (EROFS lines), checked
   against the docs:
   - claude 2.1.316: `~/.claude/` (projects, sessions, plugins;
     `.credentials.json` is there, settings docs: "On Linux, credentials are
     stored in `~/.claude/.credentials.json`"), `~/.cache/claude-cli-nodejs/`
     (MCP logs) and `~/.claude.json`, which it rewrites by a temporary file
     in HOME renamed over it, with a `~/.claude.json.lock` directory beside
     it (the docs: "a fifth file, `~/.claude.json`, that it writes for
     itself"). A bind of one file cannot take a rename over it, so the file
     is bound read-only (`--credential_files`) and claude's write of it is
     lost; the turn still succeeded with every write refused. `--help`
     writes nothing.
   - opencode 2.1.2: `~/.local/share/opencode/` even for `--help` (its log;
     troubleshooting docs: "`~/.local/share/opencode/log/opencode.log`",
     `opencode.db`, `auth.json`); with that writable a turn wrote nothing
     else (it ended at the Go plan's monthly limit, after its files). Bound
     writable also: `~/.local/state/opencode` and `~/.cache/opencode` (the
     docs' cache of provider packages); `~/.config/opencode` read-only.
   - agy 1.4.12: `~/.gemini/antigravity-cli/` (conversations, brain,
     annotations, cache, log, presence locks); the turn answered even so.
     It also tried `~/.local/bin/.update_test*`, its self-update probe:
     `~/.local/bin` stays read-only, so no update from inside a lane.
   - The programs are below HOME (`~/.local/bin/claude` ->
     `~/.local/share/claude/versions/2.1.316`, `~/.local/bin/agy`,
     `~/.npm-packages/bin/opencode`): those three directories are bound
     read-only, the command's program is named by its path, and the user's
     PATH is passed (the launcher's default is `/usr/bin:/bin`).

   The binds above were then measured in the launcher itself: one one-word
   turn of each CLI with foreman's own flags (`lane_sandbox_flags`, given
   by `--flagfile`, one flag per line), each under
   `strace -f -qq -Z -e trace=%file,%desc`
   (`.review/live-strace-{claude,agy,opencode}.txt`, not kept). `-Z` keeps only the calls that failed, so the writes that
   succeeded were read from the files of the writable binds newer than the
   runs' start (`find -newer`; other sessions' writes to `~/.claude` set
   apart by lane and session).
   - claude (`-p --model haiku`, answered "ok") wrote `~/.claude/`
     (`projects/<lane>/<session>.jsonl`, `sessions/`, `shell-snapshots/`,
     `backups/.claude.json.backup.*`, `plugins/` and `skills/synced/`),
     `~/.cache/claude-cli-nodejs/<lane>/mcp-logs-*` and `$TMPDIR` (the
     lane's `.review/tmp/claude-1000`, `cc-socks`). Refused: three opens of
     `~/.claude.json` for writing (EROFS) and three renames of
     `~/.claude.json.tmp.*` over it (EBUSY: the target is a bind; the
     temporary files were on HOME's tmpfs, lost at exit). Hidden:
     `mkdir ~/.local/state/claude/locks` failed with ENOENT, though the host
     has the directory and `locks/` in it; it is now bound writable.
   - agy (`-p ... --mode plan`, "ok") wrote `~/.gemini/antigravity-cli/`
     only (`brain/`, `conversations/`, `implicit/`, `annotations/`,
     `cache/`, `log/`, `presence/` locks, `conversation_summaries.db`).
     Refused: `~/.local/bin/.update_test*` (EROFS), its self-update probe,
     read-only on purpose.
   - opencode (`run --standalone`, `OPENCODE_DISABLE_PROJECT_CONFIG=1`)
     wrote `~/.local/share/opencode/` (`log/`, `opencode.db` and its WAL,
     `shell/`, `repos/`, and `snapshot/`, a git repository of the lane's
     files) and `$TMPDIR/opencode`; its `mkdir` of `~/.cache/opencode/bin`,
     `~/.local/state/opencode` and `~/.config/opencode` met EEXIST, and the
     last, read-only, was not written. Nothing refused. The turn ended
     "Error: Go usage limit exceeded" (exit 1), the Go plan's monthly limit,
     after the provider call; not the sandbox.
   - git, under all three: `~/.gitconfig` is hidden (20 to 74 failed opens a
     turn). Inside, `git var GIT_COMMITTER_IDENT` gave
     `Russell Harmon <russ@zeniba.har.mn>`, git's guess from GECOS and the
     host name, where
     the host's config says `russ@har.mn`: a worker's commit would carry the
     wrong address and no error. `~/.gitconfig` and the two files it names
     on this machine (`include.path` `.gitconfig.local`,
     `core.excludesfile` `~/.gitignore.global`; its other include,
     `.gitconfig.google`, is absent) are now bound read-only, when present.
   - Hidden and left so: `~/bin` and `~/.cargo/bin`, on PATH, from which no
     CLI ran anything (`bazel`, `git`, `node`, `python3` and `bash` are in
     `/usr/bin`).
4. The environment: the launcher clears it and a passed value is in
   bubblewrap's argv, readable by every local user. This machine's
   environment has `CLAUDE_CODE_MESSAGING_TOKEN`, so foreman passes an
   allow-list (PATH, the locale, TERM, USER and the like, `DCFS_*`,
   `OPENCODE_*`, and TMPDIR only when it is in the lane). Over it goes the
   agents' shell environment, `AGENT_SHELL_ENVIRONMENT` in `foreman.py`:
   so far `SHELL=/bin/bash` (russ, 2026-11-02, relayed: all agents on
   bash), from which each CLI takes its shell; the rest of that definition
   is not settled yet, and drops in there.
5. A detached process does not outlive the sandbox: `setsid sleep 3; touch F`
   started in the background by the payload never made F (the PID
   namespace's init exits with the payload and the kernel kills the rest,
   pid_namespaces(7)). A foreman session's turn starts its runs with
   `foreman.py --detach` and ends; wrapped, it would kill every run it
   started. So `foreman_session.py`'s turn is not wrapped yet: it needs runs
   started outside the turn's sandbox, a request to a host-side launcher like
   the merge spool's (a `dispatch` kind, or a second spool), which is also
   what item 1's delegation into another lane needs.
6. An escape, found on the way (slice 8, section 8b): `/run/user/UID` is
   visible read-only, and `connect(2)` to a socket needs no write to the
   mount, so a process inside that sets `XDG_RUNTIME_DIR` reaches the user's
   systemd: `systemd-run --user --wait /bin/true` from inside exited 0
   (without the variable: "Failed to connect to bus"). foreman does not pass
   the variable; hiding `/run/user/UID` (a tmpfs over it in the launcher) is
   a launcher change for its own slice.

### Slice 4, the fix round (2026-11-02, after the review of 7050f9ea6)

7. **`~/.cache/dcfs` is not bound, the spool least of all (review F1).**
   Bound read-write it gave every worker `merge-spool/answers/` (the model's
   `answers_writable`, breaking `AnswersWrittenOnlyByRunner`), `work/` (a
   forged `published` record makes the restart fast-forward main) and
   foreman's state. Now `lane_sandbox_flags` binds `foreman-prompts` below it
   read-only and a run's own `--out` by itself, and refuses (ValueError) a
   writable directory that is, holds or lies in `~/.cache/dcfs/merge-spool`.
   With no bind, HOME's tmpfs hides the spool: a worker that makes
   `answers/` or `work/` and writes a forged record there writes only into
   its own tmpfs, and nothing reaches the host (`lane_sandbox_guest_test`,
   `ForemansFlagsMakeMainReadOnly...`, with foreman's flags unmodified; fix
   round 3 dropped an `EROFS` check that added a read-only bind foreman
   never makes, finding C). The foreman's profile (section 4) will bind
   `incoming/` read-write and `answers/` read-only itself.
8. **A writable bind never lies in a read-only one (F2).** The rw binds come
   after main's, so an `--out`, `DCFS_DASHBOARD_DIR` or `DCFS_FOREMAN_DIR` in
   main or in another lane was writable over it, and a writable parent of main
   covered it. `lane_sandbox_flags` refuses both unless the directory lies in
   the lane; the launcher refuses an `--rw_dirs` that holds an `--ro_dirs`
   directory or lies in one outside the lane (`RefuseWritableOverReadOnly`,
   exit 125).
9. **The mark needs proof (F3), and a gate run is refused inside (F4).**
   `DCFS_IN_LANE_SANDBOX=1` is believed only when main is a read-only mount
   (`statvfs` `ST_RDONLY`); a host shell that exports it is refused, exit 2.
   Inside, an orchestrator-mode run with the history check needs
   `<lane>.gate` beside the lane in the read-only `lanes/`: refused up front,
   exit 2 (`--single`, `--read-only` and `--no-history-check` need none).
10. **Deliberate exemptions (F5).** `read_usage` (`agy -p /usage`),
    `read_claude_usage` and `read_opencode_export` run an agent CLI through
    `subprocess.run`, outside the sandbox: they read a meter or a finished
    session and run no model turn. `LANE_SANDBOX_UNWRAPPED_QUERIES` lists them
    and a source scan in `foreman_test` fails on any other. Routing them
    through the launcher was the alternative; it adds a bwrap start to every
    meter read and contains no model turn.
11. **A wrapped stop is a hard kill (F6).** `killpg(SIGTERM)` reaches the
    launcher, bubblewrap's monitor; the payload sits in the namespace below and
    is killed with it (`--die-with-parent`), never told. Measured in the guest
    (`SigtermOfTheLauncherIsAHardKillThePayloadNeverHears`; control: the
    payload given SIGTERM itself runs its handler). A CLI that flushes on
    SIGTERM loses the flush. `foreman.py` never resumes a worker session after
    a stop (a rerun starts a new CLI session, `--continue-branch` carries the
    commits); the only `--resume` is `foreman_session.py`'s coordinator turns
    (not wrapped yet). Forwarding the signal needs an init of our own in the
    namespace; not built.
12. **Rollout (F9).** `--lane-sandbox off` prints a notice and notes
    "unwrapped" in the run's ledger rows; `--detach` inside a sandbox is
    refused, exit 2; the launcher is found from the flag, the variable, or
    the install step's `~/.local/libexec/dcfs` (foreman builds and installs
    nothing; item 15 has why not `bazel-bin`).
13. **Booked for the spool slice (review F11), not a regression.** Every worker
    can write the shared `~/.cache/bazel` output base and the disk cache, as
    before the sandbox; a worker could poison the action cache the runner uses
    for `bazel run //tools/agents:merge_lane`. The runner gets its own output
    base and disk cache when the spool slice lands. Follow-up F454.

### Slice 4, fix round 3 (2026-11-03, after the deciding review)

14. **A lane is never, nor holds, a read-only directory (finding A).** The
    lane is bound read-write after the `--ro_dirs`, so LANE = the main
    checkout (whose `main_checkout_of` is None, so the sandbox's main fell
    back to `$DCFS_MAIN_REPO`, the lane itself) got a writable main, and a
    lane holding main the same. The launcher refuses a lane that is or holds
    any ro dir, by the names given and by where they lead
    (`RefuseLaneOverReadOnly`, exit 125; `lane_sandbox_argv_test`,
    `RefusesALaneThatIsOrHoldsAReadOnlyDirectory`); `lane_sandbox_flags`
    refuses a lane that is or holds main (`foreman_test`,
    `test_a_run_on_the_main_checkout_is_refused_and_leaves_it_alone`).
15. **The launcher comes from where no sandbox writes (finding B).**
    `bazel-bin` is in the shared output base, which every sandbox binds
    read-write, and the launcher's bubblewrap came from its runfiles there;
    a lane's own `bazel-bin` is a link its worker can repoint. A worker
    could have left a stub that runs every later run unwrapped, recorded as
    wrapped. Now `bazel run //tools/agents:install_lane_sandbox` copies the
    static launcher and the pinned bubblewrap-static to
    `~/.local/libexec/dcfs`, below the hidden HOME and bound by no sandbox
    (seen from inside: `ls ~/.local/libexec` is ENOENT; no sandbox writes it
    directly, but a deliberate worker still reaches the host by other paths,
    booked as F456 to F458); foreman takes the
    launcher from there by default, passes the `bwrap` beside it as
    `--bwrap`, and refuses (exit 2) a launcher or bubblewrap that lies, as
    named or resolved, in a lane, the output base, the disk cache, the gate
    slots, a CLI's writable directory, the dashboard or a run's output
    (`resolve_lane_sandbox_launcher`). An `--out` another run named outside
    foreman's runs directory is not known to the check.
16. **A refused bind is refused before the lane is touched (finding E).**
    `lane_sandbox_flags` runs with the other refusals, before
    `setup_git_branch`; its ValueError is an exit-2 refusal, not a crash with
    the run's branch already made.
17. **Booked: the pre-merge records (finding D, F452).** The dashboard
    directory is read-write in every sandbox (the table of section 8 says
    so) and holds the `premerge/` records that `merge_lane` trusts, so a
    worker could forge a passing record for its own tree once the spool
    lets a sandbox ask for merges. The runner's records move where no
    sandbox writes, with the spool slice.
18. **Booked: a residual race (finding F, F453).** The launcher checks each
    destination on the host, by path (`RefuseLaneOverReadOnly`,
    `RefuseWritableDirectoryOverReadOnly`), and bubblewrap resolves it again
    at mount time, inside; something writing the lane in between could swap
    a component of a destination for a link into main. Nothing of the lane
    runs then (the previous run's processes die with its namespace), so it
    is not reachable today.

### Slice 4, the `/dev/kvm` fix (2026-11-04)

19. **A sandboxed worker has `/dev/kvm`.** The default flip passed no
    `--devices`, so a sandboxed worker's tests ran their guests under TCG and
    timed out (the S4 mutation run), against
    [bazel-kvm](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/bazel-kvm.md). `lane_sandbox_flags` now
    passes `--devices=/dev/kvm` when the host has the character device (the
    caller injects the check, `is_device`); the launcher's
    `NoDeviceIsBoundUnlessItIsListed` is unchanged. The bind makes no
    path writable: the launcher binds only a character device below `/dev`,
    with the strict `--dev-bind` after bubblewrap's own `--dev /dev`
    (`lane_sandbox.cc:ResolveDevice`, `BuildBwrapArgv`), and the guest test
    (`lane_sandbox_guest_test.cc:ForemansFlagsMakeMainReadOnlyAndTheLaneWritable`)
    gets `EROFS` for main under foreman's flags, `--devices=/dev/kvm` among
    them. The model only assumes it (`KvmWidensNoWritablePath` cannot fail:
    the device is outside its `Paths`); it checks that a guest run is possible
    (`WorkerGuestPossible`; known bug `no_worker_kvm`, witness
    `ReachGuestRun`) and, with `guest` among the worker's operations in
    `MC_lane_containment.cfg`, that a guest run writes nothing; whether the
    bind widens a path is outside the model (`Write` ignores `mnt.devs`) and is
    shown by the launcher and the guest test. Every dispatched worker and
    review needs it, since each one runs Bazel; a foreman turn gets it with S7
    (section 4). Acceptance cases: (a) `lane_sandbox_guest_test`,
    `ForemansFlagsMakeMainReadOnlyAndTheLaneWritable`: foreman's own flags
    list `--devices=/dev/kvm` and a node there is seen and opened inside (the
    guest has no KVM, so the node is a character device of another number);
    (b) on the host, the `kvm` check of `lane_acceptance` (it asks a sandbox
    started with `--devices=/dev/kvm` to open the real device and records
    `opened`, `EACCES` or `ENOENT`; `not_present` when the host has none).

## 8a. Slice 3: decisions before the code (foreman-9, 2026-11-01)

Settled here so that the parts of slice 3 can be built apart.

- **Layout.** `~/.cache/dcfs/merge-spool/` holds `incoming/` (the sandbox
  writes), `answers/` (the sandbox reads, the runner writes) and `work/` (the
  runner only: one record per request in flight). Mode 0700 for the three; the
  sandbox runs as the same user.
- **Request**, `incoming/ID.json`, at most 4 KiB, no unknown key:
  `id`, `kind` (`check`, `merge` or `keep_ref`), `lane` (the number),
  `branch`, and `name` (for `keep_ref` only). `ID` is the client's
  `<unix ns>-<pid>-<counter>`, the file's stem, at most 64 bytes of digits and
  `-`. The runner checks that the id is the stem of the file it came from
  (`CheckIdMatchesStem`), so a request cannot claim another client's answer
  file. Requests are taken in the order of their names; one at a time.
- **Answer**, `answers/ID.json`, at most 64 KiB, no unknown key: `id`,
  `verdict` (`granted` or `refused`), `reason` and `output_tail` (the runner
  cuts it to 4 KiB, so a runner's answer is far below the limit; the client
  refuses a larger text, `ParseAnswer`). The client waits for it by inotify on
  `answers/` (an event; no polling loop, and the same for the runner on
  `incoming/`).
- **Validation** (a refusal is answered with its reason and runs nothing):
  kind in the closed set; `lane` is 1 to 3 digits and `lanes/lane-N` is a git
  clone; `branch` matches `[A-Za-z0-9._/-]{1,100}`, does not start with `-`,
  has no `..`, is not `main`, and `refs/heads/B` exists in the lane; `name`
  matches `[A-Za-z0-9._-]{1,60}` and does not start with `.` or `-`; for
  `keep_ref`, `refs/heads/keep-NAME` does not exist in main (a read). The
  request never names a path.
- **Who may ask for what.** The spool is not an authentication boundary: any
  sandbox of the user can write `incoming/`. The property is that nothing but
  the closed, validated, gated operations writes main (a foreman can merge
  another lane's branch only if every gate of `merge_lane` passes for it, as it
  can today).
- **The runner's checkout.** `~/Sources/dircachefs/lanes/runner`, a separate
  clone of main (not a worktree). At the start of every request: `git fetch`
  main, `checkout -B main FETCH_HEAD`, `clean -fd` (not `-x`: Bazel's symlinks
  stay). `merge_lane` runs from it as `bazel run //tools/agents:merge_lane`
  with `DCFS_MAIN_REPO` set to it: `merge_lane` finds the lanes under
  `~/Sources/dircachefs/lanes` by itself (`Env.lanes_root` comes from HOME, not
  from the main repository), and its premerge record and dashboard state are in
  the dashboard directory, so they are the lane's own.
- **Publish into main** (the runner's own git, after `merge_lane` succeeded in
  its checkout, recording `published` in `work/ID.json` before and `merged`
  after): read-only checks that main is on `main`, has no uncommitted change
  and that no untracked or ignored file of main is at a path the commits add
  or where such a path needs a directory (a tracked file or directory the
  commits replace is not in the way: `git merge` replaces it); then a
  `git fetch` of the runner's checkout into main (objects), then
  `git merge --ff-only --no-overwrite-ignore` of the checked commit in main.
  A restart that finds `published` and main not at the commit runs the
  fast-forward again; a `FastForwardMain` or `KeepRef` failure that will not
  clear makes `Recover` fail on every restart and stops the queue
  (fail-stop) until a human acts.
  A runner killed inside `git merge` in main is one: main's files are part
  way to the commit, and the error tells the operator to finish or undo that
  merge in main (section 6).
  A restart that finds `merged` or `answered` and main not at the commit
  fails stop as well: the record says the fast-forward happened, so "main is
  unchanged" would be a guess (R9; `spool_runner_test.cc`,
  `ARestartAfterTheMergeWithMainNotAtTheCommitFailsStop`).
- **A tip that is not a fast-forward of main** is refused when the request is
  taken, in seconds, naming main's tip: the lane rebases and asks again. The
  runner never rewrites a hash. The runner runs no presubmit and no test (russ,
  2026-11-01): the lane's presubmit on the exact tree is the record, and
  `merge_lane --check` verifies it.
- **Commands** go through an interface (`argv`, `cwd`, `env` -> exit code and
  the tail of the output) that tests fake; the real one is `fork`/`exec`.
- **Parts and tests.** 3a, 3b and 3c are host tests; 3d is host tests with real
  git repositories in a temporary directory and a fake `merge_lane`; 3e adds a
  guest acceptance with the real `merge_lane --check`. The runner's trace
  events of section 6 are written to a file named by `DCFS_LANE_TRACE` and a
  host test replays them against `LaneContainmentTrace.tla`.

## 8b. Slices 7 and 8: one approved messaging path per kind of agent

russ approved this requirement on 2026-11-04 (relayed by Main). The goal
is one approved messaging path per kind of agent, not "no messaging".

1. **S8 hides `/run/user/UID` from everything sandboxed.** The main reason
   is escape: the user systemd and the D-Bus there can start processes
   outside the sandbox (`systemctl --user` is one example). The `cc-socks`
   sockets are the smaller part. S8 adds a model property (a sandboxed
   process has no path to the user systemd) and a red test that a sandboxed
   process cannot reach user systemd, before the mount change.
2. **Workers and reviews get no session sockets at all.** They report
   through their run's output to their foreman.
3. **In S7, a foreman's sandbox gets exactly one route to Main**: either
   Main's socket alone or a host-side relay, whichever the design shows is
   simpler and checkable. Never the whole `cc-socks` directory.
   Foreman-to-foreman stays the inbox.

**Every agent is sandboxed but Main's interactive session** (russ,
2026-11-05: "I want all of the supported agents to be using the sandbox").
This covers workers, reviews, foremen and sub-foremen, on Claude Code,
OpenCode and agy. Main's session, the one the maintainer talks to, stays
unwrapped: "You'll be my ultimate escape hatch in case the sandbox fails."
The model (`formal/README-lane-containment.md`, "The agents' sandboxes")
states this as `AllAgentsSandboxedExceptMain`, beside the properties of items
1 to 3. Item 3 stays open between Main's socket alone and a host-side relay:
the model's README ("What it does not cover") lists why a bind of the socket
file alone is weak (it pins the inode a restarted Main replaces), so S7 decides.
The rule text for the exemption is not written yet; F881 tracks it.

## 9. Inventory of the writers of main, and what each becomes

Found by reading, 2026-10-31; the code step re-greps and the red test of slice 2
lists the same set (a writer missing here fails inside the sandbox, loudly).

| Writer | Writes | Becomes |
|---|---|---|
| `merge_lane.py` (`lane_tip` fetch, `fast_forward`, `dashboard_lanes` state) | main's objects, `refs/heads/main`, the working tree | the runner (`merge`); `--check` also, since it reads the lane's objects through main (`objects_of`) and writes nothing, but runs in the runner for one code path |
| foreman's keep-ref fetch (`git -C main fetch lane B:keep-N`) | refs in main's `.git` | the runner (`keep_ref`) |
| `dashboard.py:1180` fetch of each lane's HEAD into `LANE_REF_PREFIX+lane` in the main repo | refs in main's `.git` | deleted (slice 2a): the dashboard reads each lane's HEAD from the lane's own repo |
| `setup_lane.py` (`fetch main` into the lane) | the lane only; reads main | unchanged (main ro) |
| `review_findings.py`, `followups.py` | `docs/plan/*.tsv` in the checkout it finds (`git rev-parse --show-toplevel` of its cwd: the lane) | unchanged; the lane's copy merges through `merge_lane` |
| the orchestrator (Main) | none: it makes no commits to main | out of scope and silent (Main, 2026-10-31); the model has no actor for it |
| `foreman.py` ledger row, lane state | the dashboard directory, outside main | unchanged; the directory is a declared rw bind |
| a worker or foreman's stray command (foreman-8, 2026-10-31; the fakeroot tree, 2026-10-05; a Bazel from main, 2026-10-06) | main's tree | prevented: `EROFS` |

F293 (`a3271027`, README "Containment of a run (F293)") is detection: main must
be clean before a run and after it, OpenCode `edit` rules deny paths outside
the lane, and a brief naming a path inside main is refused. With the sandbox,
the edit rules and the post-run dirt check become defence in depth (they catch a
sandbox defect, R8) and stay; the brief refusal stays because it saves a run
that would only fail. The saved refs `keep-step-N-b` (model: repo-cache and
gate-slots binds, from which `private_gate_slots` came) and `keep-step-N-c`
(launcher bind flags, refusals, the nested-Bazel acceptance check) are
references for slices 2 and 6; read them before the launcher slice.

## 10. Rollout

A new foreman flag `--lane-sandbox=on|off`, default `on` once slice 4 lands.
`off` is not a silent fallback: it prints a notice and notes "unwrapped" in the
run's ledger rows (built, section 8 item 12), and `main_checkout_dirt` stays.
Any launcher refusal (no gate slots, a bind missing) fails the run; it never
runs unwrapped (`fail-no-answer`). A live run keeps the process it has; the
next dispatch is wrapped. The wrap lands behind `off` first, with the guest
tests, then the default flips in its own commit.

## 11. Questions

Decided (Main, 2026-10-31): (1) the runner owns one checkout at main's tip and
runs `bazel run //tools/agents:merge_lane` from it (section 5.4). (2) The
runner and the spool client are C++ (russ, 2026-10-30: "I want to move away
from Python still so whatever is left of our process will apply to that code
too"), to dcfs's bar; the spool format is the contract. (3) Main (the
orchestrator, in russ's session) is out of scope and makes no commits to main:
every merge goes through a foreman and, after this, the runner. (4)
`dashboard.py:1180`'s fetch of lane HEADs into main's refs is deleted, not
allowed as a second writer: the dashboard reads each lane's HEAD from the
lane's own repo and main's git reads the lane's objects through
GIT_ALTERNATE_OBJECT_DIRECTORIES, red test first, in slice 2a below. Nothing
but the runner writes the main repo.

For foreman-5: the C++ foreman launches with the same wrap in its launching
slice: the argv contract is
`lane_sandbox_launcher --lane=L [--ro_dirs=..] [--rw_dirs=..] -- CMD`; its
inbox pattern and the spool's should be one helper.
