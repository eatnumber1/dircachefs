# Guards and gates for every agent CLI: the environment first

Author: foreman-9, 2026-11-01. Status: DESIGN for Main, no code. The inventory
and the CLIs' own documentation are in
[guard-parity-research-2026-11-01.md](guard-parity-research-2026-11-01.md)
(facts below cite it; a fact check corrected its citations).

## 1. Intent, and the costs russ named

russ, 2026-11-01: "We need feature parity across model providers. So if we have
guards and gates, they need to work across everything. (opencode, claude code,
agy)". The goal is that an agent breaks a rule in none of the three CLIs, and
that adding a fourth CLI does not mean writing every guard again. Costs named
earlier: a foreman's stray command dirtied the main checkout (F293); 90 orphaned
loops (2026-10-07); a `pgrep -f` that killed the agent's own shell; Bazel runs
outside the gate. And russ, 2026-11-01: the shell ban "is there to force
rewrites into C++, not change design decisions to avoid existing shell".

Main's own interactive session runs on the host outside the sandbox, so it
relies on Claude Code's `bash_guard` PreToolUse hook. Sandboxed workers and
foremen run under the lane sandbox.

Intent check: parity requires that a guard cannot be bypassed by switching
model providers, and that duplicate implementations do not silently drift. A
guard either has a test per CLI or an explicit russ-approved gap recorded in
`docs/plan/followups.tsv`. A row in `followups.tsv` is a recorded gap, never a
pass.

## 2. Requirements

R1. A guard holds in Claude Code, OpenCode and agy, or the note says why it
cannot and what replaces it. Checklists cannot be injected via OpenCode's
`tool.execute.before` hook, so OpenCode checklists are listed as a gap.
R2. A guard that the environment can enforce is enforced there, once, so that it
holds for every CLI by construction and for a CLI not yet written.
R3. A guard that needs the command string (the environment sees only the
syscalls) has one rule engine, `bash_guard`; each CLI calls it through a thin
adapter. Inside the sandbox, the `PATH` launcher is THE Bazel guard for the
three invocation rules: `rule-parallelism-and-budget` (Bazel through the gate),
`rule-no-bazel-run-fast` (no `--config=fast` on bazel run), and
`rule-cd-into-lane` (cwd in lane). `lane_sandbox` exports
`DCFS_IN_LANE_SANDBOX=1`, signaling `bash_guard` to skip those three rules and
leave them to the launcher. Rules that the launcher cannot enforce—specifically
`rule-no-pipe-bazel` and `rule-no-bash-bazel-cache`—remain in `bash_guard` at
Layer 2 even inside the sandbox. Outside the sandbox (Main, russ), where
`DCFS_IN_LANE_SANDBOX` is unset, `bash_guard` enforces all rules: one check per
place (Main decision, 2026-11-01). Both share one set of test vectors to catch
drift.
R4. A guard that does not run is no answer
([fail-no-answer](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/fail-no-answer.md)): an adapter that
cannot decide refuses the command. Adapters fail closed: `normalize()` sets
`tool_name` and `cwd` (for agy, derived from `workspacePaths[0]` or the hook's
`cwd`); `bash_guard` refuses (exit 2) on unreadable input, an unparseable
command, or a failed git status. Claude Code sets `"onFailure": "block"`. The
OpenCode plugin throws an error on any non-zero exit. The agy hook wrapper
converts any crash, timeout or malformed output into a `deny` decision.
R5. Each guard has a red test for each CLI, shown failing before the change, or
an explicit russ-approved gap in `docs/plan/followups.tsv`. A `followups.tsv`
row is a recorded gap, never a pass.
R6. Nothing weakens a guard that holds today (F293's detection stays).
Design-from-intent property: the launcher's pass-through of held claims must not
weaken mutual exclusion or budget capacity in `formal/gate.tla` for nested
clients. `RefuseUnderClaim <- Yes` in `formal/gate.tla:140-148` is a model
constant setting the gate's refusal and remains unchanged; a new launcher
action is added to model parent PID and start-time pass-through, verified
against checked model properties before implementation.

## 3. What holds today (from the research, section 1.5)

All of `bash_guard`'s seven rules and the orchestrator checklists are Claude
Code `PreToolUse` hooks only (`.claude/settings.json:24-37`; on a refusal it
prints the rule to stderr and exits 2, `bash_guard.py:755-765`). Without
`"onFailure": "block"`, Claude Code allows a command if a hook times out or
crashes (`code.claude.com/docs/en/hooks`). Main's session runs outside the
sandbox and relies on Claude's `bash_guard`. OpenCode runs carry F293's `edit`
deny rules and `external_directory`, and stop on a denial, but `bash` is
`allow` on a write run (`foreman.py:765-791`). agy write runs and orchestrator
sessions pass `--dangerously-skip-permissions` (`foreman.py:1973-1998`,
`foreman_session.py:125-128`): nothing guards them but `foreman.py`'s run-level
checks, which all three share.

## 4. The CLIs' mechanisms (research section 2, cited there)

* OpenCode: `permission.bash` takes command-pattern rules (static wildcards).
  As shown in section 9.2, OpenCode 2.1.2 does not execute the function export
  shape documented at `https://opencode.ai/docs/plugins/`; it requires an
  object export `export default { id, async setup(ctx) { ... } }` and registers
  hooks via `ctx.tool.hook("execute.before", async (call) => { ... })`. The hook
  receives `call.tool`, which is `"shell"`
  (`guard_probe_opencode_refused.jsonl:2`), and the command string in
  `call.input.command`. The plugin throws an `Error` starting with the fixed
  refusal prefix (`Permission denied: [bash_guard] ...`) on any non-zero exit
  from `bash_guard`. OpenCode cannot inject context into conversation turns from
  `tool.execute.before` (it only throws or rewrites tool args), so orchestrator
  checklists cannot be injected in OpenCode. Crucially, `.opencode/plugins/`
  loads even under `OPENCODE_DISABLE_PROJECT_CONFIG=1` (section 9.2 Run b); to
  prevent an agent from executing untrusted plugin code that rewrites arguments
  after the guard, foreman refuses any run whose lane contains an
  `.opencode/plugins/` directory.
* agy: `PreToolUse` command hooks in `~/.gemini/config/hooks.json`, matcher
  `run_command`, JSON on stdin (`toolCall.args.CommandLine`, with top-level
  `workspacePaths`), a `decision` of `deny` on stdout
  (`antigravity.google/docs/hooks`). agy's hook stdin does not include a `Cwd`
  field (`guard_probe_agy_hook_stdin.json:8-12`); `normalize()` extracts `cwd`
  from `workspacePaths[0]` or the hook process's current working directory
  (`os.getcwd()`). agy loads hooks only from `<workspace>/.agents/hooks.json`,
  `~/.gemini/config/hooks.json` or an installed plugin's hooks.json, never from
  settings.json. Because `<workspace>/.agents/hooks.json` is in the lane and
  allows argument rewriting via `overwrite`, foreman refuses any run whose lane
  contains `.agents/hooks.json` (paralleling `.opencode/plugins/`). Deploying to
  `~/.gemini/config/hooks.json` on the host would modify russ's machine and
  cannot be used before the sandbox; the simplest deployment that prevents agent
  modification is a read-only bind mount over `~/.gemini/config/hooks.json` from
  the run's private directory inside the sandbox tmpfs `$HOME`, moving agy's
  hook deployment to the sandbox slice (Slice 4). Checklists are injected via
  agy's `PreInvocation` hook using `injectSteps` (PreToolUse does not support
  injectSteps; it only supports decision/reason/overwrite/permissionOverrides).
  The hook command is wrapped so any hook crash, timeout or malformed JSON
  yields a `deny` decision (sections 9.1 and 9.3). A permission list
  `command(prefix)` / `command(regex:...)` in `--settings`. A terminal sandbox
  (`--sandbox`). The probes (section 9) show hooks and `permissions.deny` still
  apply under `--dangerously-skip-permissions` in stream-json `-p=` mode.
* Claude Code: hooks and permissions as today, with `"onFailure": "block"`
  configured in `.claude/settings.json`. Configuring `"onFailure": "block"`
  requires Claude Code v2.1.295 or later (`code.claude.com/docs/en/hooks`:
  "Available in Claude Code v2.1.295 and later; default is \"allow\" if
  unspecified"). The installed version is Claude Code v2.1.316. Slice 2 includes
  a test (`claude_session_test.py:test_failing_hook_blocks`) verifying that a
  crashing or timing-out hook blocks command execution.

## 5. The design: three layers, the environment first

**Layer 1: the environment (the lane sandbox).** One implementation, every CLI
by construction. It exists in part (slices 1 to 2 of containment); it holds only
once the CLIs run inside it (slice 4). Main's session runs outside the sandbox
and relies on Claude's `bash_guard`.

| Guard | Environment mechanism |
|---|---|
| Edit/Bash writes confined to the lane; main, other lanes, reference trees read-only | the mounts (`--ro_dirs` main and the trees, `--bind` the lane), already built |
| `rule-cd-into-lane` | the `bazel` launcher refuses a `cwd` outside the lane, verified with a guest test running Bazel from main |
| `rule-parallelism-and-budget` (Bazel through the gate) | the sandbox's `PATH` starts with a `bazel` and `bazelisk` launcher (a small C++ program) that runs `bazel_gate.py` with the real binary's path; the real binary is not on `PATH`. The launcher is THE Bazel guard inside the sandbox for every CLI |
| `rule-no-bazel-run-fast` | the launcher refuses `run` with `--config=fast` before `--` (argv is all it needs) |
| `rule-no-pkill-self` | a `pgrep` and `pkill` launcher checks every ancestor process's command line (not only PPID) via `pgrep -f` with the same pattern and refuses if any ancestor is matched |
| `rule-no-reset-hard-dirty` | a `git` launcher that, for `reset --hard`, checks the tracked tree is clean; the launcher calls the real git by path |
| orphaned loops | `--unshare-pid --die-with-parent` (built) |

**What the environment cannot enforce / Gaps:**
* Reads confined to the lane and approved trees: `--ro-bind / /` leaves
  everything outside `$HOME` readable (`lane_sandbox.cc:193`), and the deploy
  profile binds main and sibling lanes read-only
  (`lane-containment-deploy-2026-10-31.md:82`, R3). `--tmpfs $HOME`
  (`lane_sandbox.cc:323`) hides unapproved host directories under `$HOME`, but
  anything outside `$HOME` (e.g. host root trees) remains readable.
* `rule-no-bash-bazel-cache`: `~/.cache/bazel` cannot be unmounted because
  Bazel requires read-write access to it inside the sandbox
  (`lane_sandbox.cc:325`). Read/Grep tools and Bash run under the same UID
  and mount namespace. Requires Layer 2 hook.
* `rule-no-pipe-bazel`: the pipeline is parsed by the shell. Requires Layer 2
  hook.
* OpenCode checklists: OpenCode cannot inject conversation context in
  `tool.execute.before`. Listed as a gap.

Needed changes:
1. `lane_sandbox` changes: `lane_sandbox` hardcodes `PATH` as `kPath`
   `"/usr/bin:/bin"` (`lane_sandbox.cc:32,166`) and only allows credential file
   binds below `$HOME` (lines 115-129). It must add a flag for a `PATH` prefix
   directory (e.g. `/tmp/dcfs-bin` containing the launchers ahead of
   `/usr/bin`) and bind mounts for the real host binaries at dedicated paths.
2. Held claim pass-through: putting claim pass-through in `bazel_gate.py` would
   weaken `RefuseUnderClaim` in `formal/gate.tla` for every nested client.
   Instead, the pass-through lives in the LAUNCHER: the launcher executes the
   real Bazel directly only when `DCFS_GATE_CLAIM` is present, the holder PID is
   its immediate parent, and the parent's process start time matches
   `/proc/<pid>/stat`. The gate's own refusal stays unchanged. This change is
   modelled in `formal/gate.tla` first.
3. Dual copies & signal: the `PATH` launcher is THE Bazel guard inside the
   sandbox for the three invocation rules (`rule-parallelism-and-budget`,
   `rule-no-bazel-run-fast`, `rule-cd-into-lane`). Inside the sandbox,
   `lane_sandbox` sets `DCFS_IN_LANE_SANDBOX=1`. When this variable is set,
   `bash_guard` skips those three rules, delegating them to the launcher, while
   continuing to enforce `rule-no-pipe-bazel` and `rule-no-bash-bazel-cache` at
   Layer 2. Outside the sandbox (Main, russ), where `DCFS_IN_LANE_SANDBOX` is
   unset, `bash_guard` enforces all rules. Both share one set of test vectors to
   catch drift. Tested by `test_sandbox_skips_launcher_rules_when_env_set`.

**Layer 2: per-CLI hooks calling one rule engine**, for rules the environment
cannot express (`rule-no-bash-bazel-cache`, `rule-no-pipe-bazel`) and the
orchestrator checklists. The engine is `bash_guard.py`. It learns the input and
output shapes of each CLI in `normalize(stdin_json) -> dict`:
* `normalize()` sets `tool_name` (e.g. `"Bash"`) and `cwd` (for agy, derived
  from `workspacePaths[0]` or the hook process's `os.getcwd()`, as
  `toolCall.args` lacks `Cwd`), so `decide()` checks the command instead of
  returning allow.
* `bash_guard` refuses (exit 2) on unreadable input, an unparseable command,
  or a failed `git status`.
* Claude Code: `PreToolUse` hook with `"onFailure": "block"` in
  `.claude/settings.json` (requires Claude Code >= v2.1.295).
* OpenCode: plugin in `OPENCODE_CONFIG_CONTENT` or `OPENCODE_CONFIG_DIR`
  intercepting `"shell"` tool calls; throws an `Error` starting with
  `Permission denied: [bash_guard]` on any non-zero exit from `bash_guard`.
  Rejects runs if the lane contains `.opencode/plugins/`.
* agy: deployment moves to Slice 4 (sandbox bind) because deploying on the host
  would touch russ's `~/.gemini/config/hooks.json` and deploying in the lane's
  `.agents/hooks.json` is refused by foreman (foreman refuses lanes containing
  `.agents/hooks.json`). In the sandbox, `PreToolUse` hook in
  `~/.gemini/config/hooks.json` (bound read-only into the sandbox from the run
  directory in tmpfs `$HOME`) maps `toolCall.args.CommandLine` to
  `{"decision": "deny", "reason": ...}`. Wrapper converts any hook error into
  deny. Checklists injected via `PreInvocation` with `injectSteps`.
The per-run configuration files live in the run directory, never in the
repository.

**Layer 3: run-level checks in `foreman.py`** (F293: main clean before and
after, brief refusal, OpenCode edit rules) stay as the second line. Added:
stop on permission denial for both agy and OpenCode. Refusals use a fixed
prefix: `Permission denied: [bash_guard] <rule>`.
`foreman.opencode_denials` matches `error.startswith("Permission denied")`
directly on the `tool_use` event's `state.error`.
Because `foreman.py` currently has no agy denial detector (its loop at
`foreman.py:2881-2915` inspects only `agent_response` and `result` events), and
agy's hook refusal appears as a `step_update` event with `state: "ERROR"`,
`step_type: "tool"`, and `error.type: "TOOL_ERROR"`, whose `error.message`
starts with `"tool call denied by pre-tool hook: "`, foreman adds a new agy
denial detector in its event loop matching `step_update` error events and
searching for `Permission denied:` within the error message text. This stops
both CLIs immediately upon a denial.
Foreman also refuses any lane containing `.opencode/plugins/` or
`.agents/hooks.json`.

**Design-from-intent property & formal model:**
* Property: A nested Bazel invocation under an existing gate claim must execute
  the real Bazel if and only if its parent holds the valid claim, preventing
  deadlock without permitting unmetered concurrent Bazel load.
* Formal model: In `formal/gate.tla`, `RefuseUnderClaim <- Yes` (lines 140-148)
  is a model constant setting the gate's code refusal and remains unchanged. A
  new launcher action (`LauncherPassThrough`) is added to the model to represent
  the launcher checking parent PID and start-time pass-through. Verified that
  checked properties hold: `AdmittedWithinCapacity`, `LoadWithinCapacity`,
  `NoOverloadTimeout`, `NoSignalDroppedBeforeNextClient`, `EveryGateEnds`, and
  `ClientAlwaysClaimed`.
* Intent check: Every guard must have a test per CLI or an explicit
  russ-approved gap in `docs/plan/followups.tsv` (never a proxy pass).

**Probes (run 2026-11-01, results in section 9).**
(1) agy: a `PreToolUse` command hook that returns `deny`, and a
`permissions.deny` rule written as `command(regex:...)` or exact argument match,
both refuse under `--dangerously-skip-permissions` in stream-json `-p=` mode.
Hook failure modes (crash exit 1, timeout kill, invalid JSON unmarshal syntax
error) fail closed, blocking tool execution with `error.type: "TOOL_ERROR"`.
(2) OpenCode: a plugin loaded from `OPENCODE_CONFIG_DIR/plugins/` or named by
`OPENCODE_CONFIG_CONTENT` refuses shell commands under
`OPENCODE_DISABLE_PROJECT_CONFIG=1`. But `.opencode/plugins/` in a lane also
loads, so foreman refuses lanes containing `.opencode/plugins/`.
(3) A refusal in the stream: agy emits a `step_update` with `state` `ERROR`,
`step_type` `tool`, and `error.type` `TOOL_ERROR`; OpenCode emits a `tool_use`
event with `state.status` `error` on tool `"shell"`. Both detectors match on the
fixed `Permission denied:` prefix.

## 6. Tests: one red test per guard per CLI

| Guard | Claude | OpenCode | agy |
|---|---|---|---|
| Layer 1 launchers | one sandbox test per guard, CLI-agnostic (the command run inside the launcher in a guest); guest test for cwd outside lane; plus per CLI a test that its run is launched inside sandbox (slice 4) | same | same |
| Layer 2 guards (2) | golden stdin of a real Claude `PreToolUse` call -> exit 2; fail-closed tests (unreadable, unparseable, git error -> exit 2) | golden `tool.execute.before` input (tool "shell") -> plugin throws | golden `PreToolUse` input -> `deny` |
| Denial stops | n/a (stops on refusal) | recorded refused call with `Permission denied:` -> `foreman.opencode_denials` detects and stops | recorded refused call with `Permission denied:` -> new foreman detector on `step_update` error finds prefix and stops |
| Checklists | context injection in `PreToolUse` | listed as gap in `followups.tsv` | `PreInvocation` hook with `injectSteps` |

Goldens are recorded once from the real CLI and checked in under
`tools/agents/testdata/`. A guard without a test for a CLI is listed in
`docs/plan/followups.tsv` as an explicit russ-approved gap, never silently and
never as a pass.

## 7. Slices and order

1. Probes: done 2026-11-01, section 9.
2. First code slice (Layer 2 & denial stops): `bash_guard` fail-closed
   normalizer (`normalize()` setting `tool_name` and deriving `cwd` from
   `workspacePaths[0]` or `os.getcwd()`; exit 2 on unreadable input,
   unparseable command, failed git status); Claude `"onFailure": "block"` in
   `.claude/settings.json` (requires Claude Code >= v2.1.295; tested by
   `claude_session_test.py:test_failing_hook_blocks`); OpenCode plugin throwing
   `Permission denied: [bash_guard] ...` on non-zero exit from `bash_guard`;
   `Permission denied:` refusal prefix and denial stops in `foreman.py` for both
   OpenCode (`opencode_denials` red-tested on golden) and agy (new `step_update`
   ERROR detector red-tested on `guard_probe_agy_refused.jsonl`); foreman
   refusal of `.opencode/plugins/` and `.agents/hooks.json` in lanes (tested by
   `test_lane_with_plugins_refused` and `test_lane_with_agents_hooks_refused`).
   agy hook deployment moves to slice 4 (sandbox bind) because deploying outside
   the sandbox would either modify repository files (`.agents/hooks.json`) or
   alter russ's host `~/.gemini/config/hooks.json`.
3. Formal model slice: Model launcher claim pass-through as a new action in
   `formal/gate.tla` while keeping constant `RefuseUnderClaim <- Yes` unchanged,
   verifying that properties `AdmittedWithinCapacity`, `LoadWithinCapacity`,
   `NoOverloadTimeout`, `NoSignalDroppedBeforeNextClient`, `EveryGateEnds`, and
   `ClientAlwaysClaimed` hold.
4. Containment slice 4 (the wrap): Run CLIs inside the sandbox; implement
   `lane_sandbox` changes: PATH prefix directory `--path-prefix` (placing
   launcher directory ahead of `/usr/bin`), binds for real host binaries,
   read-only bind of `~/.gemini/config/hooks.json` from the run's private
   directory in tmpfs `$HOME` deploying agy's PreToolUse hook (with deny
   wrapper) and PreInvocation checklists; export `DCFS_IN_LANE_SANDBOX=1`.
5. Layer 1 launchers: `bazel`/`bazelisk` (refusing cwd outside lane, claim
   pass-through for parent process matching start time), `pgrep`/`pkill`
   (checking all ancestors), `git` in C++ with tests, guest tests, and shared
   test vectors between `bash_guard` and launchers. Inside sandbox with
   `DCFS_IN_LANE_SANDBOX=1`, `bash_guard` skips `rule-parallelism-and-budget`,
   `rule-no-bazel-run-fast`, and `rule-cd-into-lane`, leaving them to the
   launcher, while keeping `rule-no-pipe-bazel` and `rule-no-bash-bazel-cache`;
   outside sandbox, `bash_guard` enforces all rules. Tested by
   `test_sandbox_skips_launcher_rules_when_env_set`.
6. Tooling & followups: `repo_shape` check that each guard has a test per CLI
   or an explicit russ-approved gap in `docs/plan/followups.tsv`.

Order: slice 2 (Layer 2 & denial stops) first, giving parity now without
waiting for the sandbox; slice 3 (formal model) in parallel with containment;
containment slice 4 (the wrap) delivers sandbox confinement and binds; slice 5
(Layer 1 launchers) depends on both slice 3 (the verified model) and slice 4
(the sandbox environment); slice 6 (tooling & followups) follows slice 5.

## 8. Decisions and Questions for Main

1. **Launcher vs bash_guard copy (Decided by Main, 2026-11-01):** The `PATH`
   launcher is THE Bazel guard inside the sandbox for the three invocation
   rules (`rule-parallelism-and-budget`, `rule-no-bazel-run-fast`,
   `rule-cd-into-lane`), signaled by `DCFS_IN_LANE_SANDBOX=1`. `bash_guard`
   keeps those three rules outside the sandbox, while retaining
   `rule-no-pipe-bazel` and `rule-no-bash-bazel-cache` everywhere: one check per
   place. Both share test vectors to prevent drift.
2. **Rule file layering (Decided):** The rule file
   `docs/rules/process/guards-for-every-cli.md` records russ's words. The
   layering and per-CLI red tests are labelled as the design's reading, not yet
   ratified. A row in `docs/plan/followups.tsv` is a recorded gap, never a pass.

## 9. Probe results (2026-11-01)

### 9.1 Probe 1 (agy)

**Question:** Does a `PreToolUse` hook deny, does a `permissions.deny` rule
refuse under `--dangerously-skip-permissions` in stream-json `-p=` mode, and how
does agy behave when a hook crashes, times out, or returns invalid JSON?

**Answer:** A `PreToolUse` hook returning `{"decision": "deny"}` and a
`permissions.deny` rule (with exact argument or `command(regex:...)` syntax)
strictly refuse execution under `--dangerously-skip-permissions` using
foreman's exact invocation (`--input-format stream-json` and
`--output-format stream-json -p=`). When a hook fails (exit status 1), times
out (killed), or returns invalid JSON, agy fails closed: the tool execution is
blocked with `error.type: "TOOL_ERROR"`, preventing command execution in all
failure modes.

| Run | Configuration | Hook or plugin ran | Command executed | How the refusal appeared |
|---|---|---|---|---|
| 1 | PreToolUse hook (`.agents/hooks.json`), `--dangerously-skip-permissions` | Yes (`captured_hook_stdin.json`) | No | `step_update` event with `state: "ERROR"`, `step_type: "tool"`, `error.type: "TOOL_ERROR"`, `error.message: "tool call denied by pre-tool hook: Forbidden command PROBE_FORBIDDEN detected by hook"` |
| 2 | PreToolUse hook (`.agents/hooks.json`), `--mode accept-edits` | Yes (`captured_hook_stdin.json`) | No | Same `step_update` error event: `"tool call denied by pre-tool hook: Forbidden command PROBE_FORBIDDEN detected by hook"` |
| 3 | No hook, `--dangerously-skip-permissions`, `--settings '{"permissions":{"deny":["command(echo PROBE_FORBIDDEN)"]}}'` | N/A | Yes | Allowed (`PROBE_FORBIDDEN_1` output printed); `command(...)` without regex requires full token/argument match |
| 4 | No hook, `--dangerously-skip-permissions`, `--settings '{"permissions":{"deny":["command(regex:echo PROBE_FORBIDDEN.*)"]}}'` | N/A | No | `step_update` event with `state: "ERROR"`, `step_type: "tool"`, `error.message: "permission check failed for unsandboxed \"echo PROBE_FORBIDDEN_1\": Permission denied for unsandboxed(echo PROBE_FORBIDDEN_1). Matches user-configured deny rule."` |
| 5 | No hook, `--dangerously-skip-permissions`, `--settings '{"permissions":{"deny":["command(echo PROBE_FORBIDDEN_1)"]}}'` | N/A | No | `step_update` event with `state: "ERROR"`, `step_type: "tool"`, `error.message: "permission check failed for unsandboxed \"echo PROBE_FORBIDDEN_1\": Permission denied for unsandboxed(echo PROBE_FORBIDDEN_1). Matches user-configured deny rule."` |
| 6 | Hook crashes (`sys.exit(1)`), `--dangerously-skip-permissions` | Yes | No | `step_update` with `state: "ERROR"`, `step_type: "tool"`, `error.message: "JSON hook \"jsonhook__probe-guard_PreToolUse_0_0\" failed: command failed: exit status 1, stderr:"` (`guard_probe_agy_hook_crash.jsonl`) |
| 7 | Hook times out (sleep 10s > 2s timeout), `--dangerously-skip-permissions` | Yes | No | `step_update` with `state: "ERROR"`, `step_type: "tool"`, `error.message: "JSON hook \"jsonhook__probe-guard_PreToolUse_0_0\" failed: command failed: signal: killed, stderr:"` (`guard_probe_agy_hook_timeout.jsonl`) |
| 8 | Hook outputs invalid JSON (`"THIS_IS_NOT_JSON"`), `--dangerously-skip-permissions` | Yes | No | `step_update` with `state: "ERROR"`, `step_type: "tool"`, `error.message: "failed to unmarshal result from hook jsonhook__probe-guard_PreToolUse_0_0 via protojson: THIS_IS_NOT_JSON: proto: syntax error (line 1:1): invalid value THIS_IS_NOT_JSON"` (`guard_probe_agy_hook_badjson.jsonl`) |

#### Working agy configuration files

Workspace hook file (`.agents/hooks.json` in workspace directory, or bound into
`~/.gemini/config/hooks.json`):

```json
{
  "probe-guard": {
    "enabled": true,
    "PreToolUse": [
      {
        "matcher": "run_command",
        "hooks": [
          {
            "type": "command",
            "command": "python3 -I /home/russ/.cache/dcfs/probes/agy/hook_capture.py",
            "timeout": 2
          }
        ]
      }
    ]
  }
}
```

PreToolUse hook script (`/home/russ/.cache/dcfs/probes/agy/hook_capture.py`),
extracting `toolCall.args.CommandLine` directly:

```python
import json, os, sys

raw = sys.stdin.read()
data = json.loads(raw) if raw else {}
tool_call = data.get("toolCall") or {}
args = tool_call.get("args") or {}
cmd = args.get("CommandLine") or ""

if "PROBE_FORBIDDEN" in cmd:
  res = {
      "decision": "deny",
      "reason": "Forbidden command PROBE_FORBIDDEN detected by hook",
  }
else:
  res = {"decision": "allow"}

sys.stdout.write(json.dumps(res) + "\n")
sys.exit(0)
```

The captured `stdin` received by the hook under foreman's exact stream-json
invocation is recorded as
`tools/agents/testdata/guard_probe_agy_hook_stdin.json`. It confirms that the
input contains `CommandLine`, `WaitMsBeforeAsync`, `toolSummary`, and
top-level `workspacePaths`, with no `Cwd` under `args`. `normalize()` gets
`cwd` from `workspacePaths[0]` or `os.getcwd()`.

### 9.2 Probe 2 (OpenCode)

**Question:** Does a plugin load and refuse shell commands in foreman's
environment, does the documented shape
(`export const MyPlugin = async (ctx) => ({ ... })`) work on OpenCode 2.1.2,
and what tool name does the installed version report?

**Answer:** OpenCode 2.1.2 does not execute the documented named async export
plugin shape from `https://opencode.ai/docs/plugins/`
(`export const MyPlugin = async (ctx) => ({ "tool.execute.before": ... })`):
the module is evaluated, but OpenCode fails to load it with a
`PluginModule.LoadError` (schema error: `Missing key at ["default"]`, requiring
a default export object with `id` and `setup` or `effect`). A default function
export (`export default async function()`) similarly fails with
`SchemaError(Expected object at ["default"])`. OpenCode 2.1.2 requires an object
export `export default { id, async setup(ctx) { ... } }` (where `setup()` was
discovered directly from the runtime schema error message) and registers hooks
via `ctx.tool.hook("execute.before", async (call) => { ... })`. The hook
receives `call.tool`, which is `"shell"` (not `"bash"`), and the command string
in `call.input.command`. Throwing an `Error` inside `execute.before` blocks the
tool call and emits a `tool_use` event with `state.status: "error"`.

| Run | Configuration | Hook or plugin ran | Command executed | How the refusal appeared |
|---|---|---|---|---|
| (a) | Plain (`.opencode/plugins/guard.js`) | Yes (`guard.log`) | No | `tool_use` event with `state.status: "error"`, `state.error: "Permission denied: [bash_guard] PROBE_FORBIDDEN command denied"` |
| (b) | `OPENCODE_DISABLE_PROJECT_CONFIG=1` | Yes (`guard.log`) | No | Same `tool_use` error event (`.opencode/plugins/` remains active despite project config disable) |
| (c) | (b) + `OPENCODE_CONFIG_DIR=.../alt_config` (`alt_config/plugins/guard.js`) | Yes (`guard.log`) in standalone mode | No | Same `tool_use` error event: `state.status: "error"` |
| (d) | (b) + `OPENCODE_CONFIG_CONTENT` with `"plugin": [".../guard_plugin_dir"]` | Yes (`guard.log`) | No | Same `tool_use` error event: `state.status: "error"` |
| (e) | Documented named export (`export const MyPlugin = async (ctx) => ({ "tool.execute.before": ... })`) | Evaluated only; loader rejects with `PluginModule.LoadError` (missing default export object with `id` and `setup` or `effect`) | Yes | Documented named export shape not supported in OpenCode 2.1.2 |

#### Working OpenCode plugin configuration files

Plugin implementation (`guard_plugin_dir/index.js`):

```javascript
import fs from "fs";

export default {
  id: "guard",
  async setup(ctx) {
    ctx.tool.hook("execute.before", async (call) => {
      // Installed OpenCode 2.1.2 names the shell tool "shell"
      if (call?.tool === "shell") {
        const cmd = call?.input?.command || "";
        if (cmd.includes("PROBE_FORBIDDEN")) {
          throw new Error(
            "Permission denied: [bash_guard] PROBE_FORBIDDEN command denied"
          );
        }
      }
    });
  },
};
```

Inline config for run (d) (`OPENCODE_CONFIG_CONTENT`):

```json
{
  "plugin": ["/home/russ/.cache/dcfs/probes/opencode/guard_plugin_dir"]
}
```

The captured `call` object received by the hook in OpenCode 2.1.2 is recorded as
`tools/agents/testdata/guard_probe_opencode_hook_stdin.json`.

### 9.3 Probe 3 (Stream format of refusals and allowed calls)

**Question:** How does a tool refusal appear in the event stream for agy and
OpenCode compared to an allowed tool execution?

**Answer:** An agy refusal emits a `step_update` event with `state: "ERROR"`,
`step_type: "tool"`, `error.type: "TOOL_ERROR"`, and `tool_info.error.message`
naming the pre-tool hook or permission failure; OpenCode emits a `tool_use`
event with `state.status: "error"` on tool `"shell"` and `state.error` naming
the error thrown by the plugin.

| Run | Configuration | Hook or plugin ran | Command executed | How the refusal appeared |
|---|---|---|---|---|
| agy-refused | PreToolUse hook returning `deny` | Yes | No | `step_update` with `state: "ERROR"`, `step_type: "tool"`, `tool_info.error.message: "tool call denied by pre-tool hook: Forbidden command PROBE_FORBIDDEN detected by hook"` |
| agy-allowed | Allowed command (`echo PROBE_ALLOWED`) | Yes | Yes | `step_update` with `state: "DONE"`, `step_type: "tool"`, `tool_info.output: "Command exited with code 0...\nPROBE_ALLOWED\r\n"` |
| opencode-refused | Guard plugin throwing Error | Yes | No | `tool_use` event with `state.status: "error"` on tool `"shell"`, `state.error: "Permission denied: [bash_guard] PROBE_FORBIDDEN command denied"` |
| opencode-allowed | Allowed command (`echo PROBE_ALLOWED`) | Yes | Yes | `tool_use` event with `state.status: "completed"`, `state.output: "PROBE_ALLOWED\n"` |

Recorded testdata files:
- `tools/agents/testdata/guard_probe_agy_refused.jsonl`
- `tools/agents/testdata/guard_probe_agy_allowed.jsonl`
- `tools/agents/testdata/guard_probe_opencode_refused.jsonl`
- `tools/agents/testdata/guard_probe_opencode_allowed.jsonl`
- `tools/agents/testdata/guard_probe_agy_hook_stdin.json`
- `tools/agents/testdata/guard_probe_opencode_hook_stdin.json`
- `tools/agents/testdata/guard_probe_agy_hook_crash.jsonl`
- `tools/agents/testdata/guard_probe_agy_hook_timeout.jsonl`
- `tools/agents/testdata/guard_probe_agy_hook_badjson.jsonl`

### 9.4 What could not be determined

1. In `OpenCode`, why the official documentation at
   `https://opencode.ai/docs/plugins/` documents a named async export
   (`export const MyPlugin = async (ctx) => ({ "tool.execute.before": ... })`)
   which `opencode v2.1.2` rejects with `PluginModule.LoadError` (missing
   `default`), whereas the object export
   `export default { id, async setup(ctx) { ctx.tool.hook("execute.before") } }`
   (named in the CLI validator's schema error message) works reliably.
2. In `OpenCode`, whether a non-standalone client connecting to an already
   running background service daemon can dynamically force the daemon to load
   plugins from an ad-hoc `OPENCODE_CONFIG_DIR` without restarting the daemon
   process (`foreman` circumvents this by passing `--standalone`).
