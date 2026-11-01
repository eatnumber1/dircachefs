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

## 2. Requirements

R1. A guard holds in Claude Code, OpenCode and agy, or the note says why it
cannot and what replaces it.
R2. A guard that the environment can enforce is enforced there, once, so that it
holds for every CLI by construction and for a CLI not yet written.
R3. A guard that needs the command string (the environment sees only the
syscalls) has one rule engine, `bash_guard`; each CLI calls it through a thin
adapter. No second copy of a rule.
R4. A guard that does not run is no answer
([fail-no-answer](/docs/rules/process/fail-no-answer.md)): an adapter that
cannot decide refuses the command.
R5. Each guard has a red test for each CLI, shown failing before the change.
R6. Nothing weakens a guard that holds today (F293's detection stays).

## 3. What holds today (from the research, section 1.5)

All of `bash_guard`'s seven rules and the orchestrator checklists are Claude
Code `PreToolUse` hooks only (`.claude/settings.json:24-37`; on a refusal it
prints the rule to stderr and exits 2, `bash_guard.py:755-765`). OpenCode runs
carry F293's `edit` deny rules and `external_directory`, and stop on a denial,
but `bash` is `allow` on a write run (`foreman.py:765-791`). agy write runs and
orchestrator sessions pass `--dangerously-skip-permissions`
(`foreman.py:1973-1998`, `foreman_session.py:125-128`): nothing guards them
but `foreman.py`'s run-level checks, which all three share.

## 4. The CLIs' mechanisms (research section 2, cited there)

* OpenCode: `permission.bash` takes command-pattern rules (static wildcards); a
  plugin's `tool.execute.before(input, output)` can refuse a `bash` call by
  throwing, with `output.args.command` in hand. The probes (section 9) show a
  plugin loads under `OPENCODE_DISABLE_PROJECT_CONFIG=1` and can be named by
  `OPENCODE_CONFIG_CONTENT`.
* agy: `PreToolUse` command hooks in `<workspace>/.agents/hooks.json` or
  `~/.gemini/config/hooks.json`, matcher `run_command`, JSON on stdin
  (`toolCall.args.CommandLine`, `Cwd`), a `decision` of `deny` on stdout. A
  permission list `command(prefix)` / `command(regex:...)` in `--settings`. A
  terminal sandbox (`--sandbox`). The probes (section 9) show hooks and
  `permissions.deny` still apply under `--dangerously-skip-permissions` in
  headless `-p` mode.
* Claude Code: hooks and permissions as today.

## 5. The design: three layers, the environment first

**Layer 1: the environment (the lane sandbox).** One implementation, every CLI
by construction. It exists in part (slices 1 to 2 of containment); it holds only
once the CLIs run inside it (slice 4).

| Guard | Environment mechanism |
|---|---|
| Edit/Bash writes confined to the lane; main, other lanes, reference trees read-only | the mounts (`--ro_dirs` main and the trees, `--bind` the lane), already built |
| Reads confined to the lane and the approved trees | HOME is a tmpfs; only the bound paths exist |
| `rule-cd-into-lane` | main is read-only and the working directory is the lane, so a Bazel run from main fails with `EROFS` at its first write |
| `rule-parallelism-and-budget` (Bazel through the gate) | the sandbox's `PATH` starts with a `bazel` and `bazelisk` launcher (a small C++ program) that runs `bazel_gate.py` with the real binary's path; the real binary is not on `PATH` |
| `rule-no-bazel-run-fast` | the launcher refuses `run` with `--config=fast` before `--` (argv is all it needs) |
| `rule-no-pkill-self` | a `pgrep` and `pkill` launcher refuses `-f` with a pattern that matches its parent's command line (`/proc/PPID/cmdline`); the PID namespace already confines what a pattern can reach |
| `rule-no-reset-hard-dirty` | a `git` launcher that, for `reset --hard`, checks the tracked tree is clean; the launcher calls the real git by path |
| orphaned loops | `--unshare-pid --die-with-parent` (built) |

Needed changes: `bazel_gate.py` accepts a parent claim passed through
(`DCFS_GATE_CLAIM`) and does not refuse its own launcher as `looping_wrapper`
(the research, 3.2 item 4); the launchers are C++ (new process code is not
written in Python, russ 2026-10-30), each with its own tests. A path to the
real binary by absolute name bypasses a launcher: the sandbox does not bind the
real `bazel` into the places a shell finds it, and the launcher is bound over
the host's own path where the host has one. This is not a security boundary
(P2 is not one); it removes the accident, which is what the rules guard.

**Layer 2: per-CLI hooks calling one rule engine**, only for rules the
environment cannot express because they read the shell command string:
`rule-no-bash-bazel-cache` (a `cat` of the cache is a process the sandbox must
allow, since Bazel reads it), `rule-no-pipe-bazel` (the pipeline is parsed by
the shell), and the orchestrator checklists (context injection). The engine
stays `bash_guard.py`; it learns the input and output shapes of each CLI in
one function (`normalize(stdin_json) -> command, cwd, agent` and
`answer(refusal)`): Claude's (as today), OpenCode's (a one-line plugin that
runs `bash_guard.py` with `{"tool_input": {"command": ...}}` and throws on
exit 2) and agy's (a `hooks.json` command hook; `toolCall.args.CommandLine`
in, `{"decision": "deny","reason":...}` out). The two new configuration files
are generated for the run and live in the run's directory, never in the
repository's `.claude`.

**Layer 3: run-level checks in `foreman.py`** that already hold for all three
(F293: main clean before and after, brief refusal, OpenCode edit rules) stay as
the second line. Added: stop on a permission denial for agy, once the probes
below say where agy reports a denial.

**Probes (run 2026-11-01, results in section 9).** The three unknown facts
are answered, and both answers favour hooks:
(1) agy: a `PreToolUse` command hook that returns `deny`, and a
`permissions.deny` rule written as `command(regex:...)`, both still refuse
under `--dangerously-skip-permissions` in `-p` mode (a `command(...)` rule
without `regex:` needs the whole argument to match). So agy keeps its mode and
gets the hook; no change of mode is needed.
(2) OpenCode: a plugin loaded from `.opencode/plugins/`, from
`OPENCODE_CONFIG_DIR/plugins/`, or named by a `plugin` entry of
`OPENCODE_CONFIG_CONTENT` refuses a bash command under
`OPENCODE_DISABLE_PROJECT_CONFIG=1` (foreman runs `opencode run` standalone, as
in the probe). Foreman's `OPENCODE_CONFIG_CONTENT` carries the plugin entry.
(3) A refusal in the stream: agy emits a `step_update` with `state` `ERROR`,
`step_type` `tool` and the hook's or the rule's message in the error;
OpenCode emits a `tool_use` event with `state.status` `error` and the thrown
message. The four recorded streams are
`tools/agents/testdata/guard_probe_{agy,opencode}_{refused,allowed}.jsonl`; they
are the goldens for the stop-on-denial detector and for the adapters' tests.
Not determined: section 9.4.

## 6. Tests: one red test per guard per CLI

| Guard | Claude | OpenCode | agy |
|---|---|---|---|
| Layer 1 guards | one sandbox test per guard, CLI-agnostic (the command run inside the launcher in a guest); plus per CLI a test that its run is launched inside the sandbox (slice 4) | same | same |
| Layer 2 guards (3) | the golden stdin of a real Claude `PreToolUse` call -> exit 2 | the golden `tool.execute.before` input from a real OpenCode run -> the plugin throws | the golden `PreToolUse` input from a real agy run -> `deny` |
| agy denial stop | n/a | n/a | a recorded refused call -> `foreman` stops |

Goldens are recorded once from the real CLI, as `claude_usage`'s captures are,
and checked in. A guard without a test for a CLI is listed in the rule file's
table as a known gap with a row, never silently.

## 7. Slices and order

1. Probes (3, with recorded results): done 2026-11-01, section 9.
2. Layer 1 launchers: `bazel`/`bazelisk`, `pgrep`/`pkill`, `git` in C++ with
   tests, and the `bazel_gate.py` changes. Needs the sandbox only for the guest
   tests.
3. Slice 4 of containment (the wrap): the CLIs run inside the sandbox with the
   launchers first on `PATH`.
4. Layer 2: `bash_guard`'s normalizer, the OpenCode plugin and the agy hook,
   with goldens.
5. agy: keep `--dangerously-skip-permissions` (the probe shows the hook and
   the deny rules still apply), and add the denial stop from the recorded
   stream.
6. The rule file's table (below) and a `repo_shape` check that each
   `bash_guard` rule has a test per CLI or a row.

Order against containment slice 3 (the runner): this design and the probes now,
in parallel; slices 2 to 5 after containment slice 4.

## 8. Questions for Main

1. May a `PATH` launcher stand in for `bash_guard`'s Bazel rules inside the
   sandbox while `bash_guard` keeps the rest (Layer 2)? Both then check the
   Bazel rules for Claude; the launcher is the one that holds for the others.
2. The rule file, `docs/rules/process/guards-for-every-cli.md`, homes russ's
   words and the layering; it says the table of section 6 is the evidence.

## 9. Probe results (2026-11-01)

### 9.1 Probe 1 (agy)

**Question:** Does a `PreToolUse` hook deny, and does a `permissions.deny` rule,
still refuse a command under `--dangerously-skip-permissions` in headless `-p`
mode?

**Answer:** Both a `PreToolUse` hook returning `{"decision": "deny"}` and a
`permissions.deny` rule (with exact argument or `command(regex:...)` syntax)
strictly refuse execution under `--dangerously-skip-permissions` in headless
`-p` mode.

| Run | Configuration | Hook or plugin ran | Command executed | How the refusal appeared |
|---|---|---|---|---|
| 1 | PreToolUse hook (`.agents/hooks.json`), `--dangerously-skip-permissions` | Yes (`hook_stdin.log`) | No | `step_update` event with `state: "ERROR"`, `step_type: "tool"`, `error.message: "tool call denied by pre-tool hook: Forbidden command PROBE_FORBIDDEN detected by hook"` |
| 2 | PreToolUse hook (`.agents/hooks.json`), `--mode accept-edits` | Yes (`hook_stdin.log`) | No | Same `step_update` error event: `"tool call denied by pre-tool hook: Forbidden command PROBE_FORBIDDEN detected by hook"` |
| 3 | No hook, `--dangerously-skip-permissions`, `--settings '{"permissions":{"deny":["command(echo PROBE_FORBIDDEN)"]}}'` | N/A | Yes | Allowed (`PROBE_FORBIDDEN_1` output printed); `command(...)` without regex requires full token/argument match |
| 4 | No hook, `--dangerously-skip-permissions`, `--settings '{"permissions":{"deny":["command(regex:echo PROBE_FORBIDDEN.*)"]}}'` | N/A | No | `step_update` event with `state: "ERROR"`, `step_type: "tool"`, `error.message: "permission check failed for unsandboxed \"echo PROBE_FORBIDDEN_1\": Permission denied for unsandboxed(echo PROBE_FORBIDDEN_1). Matches user-configured deny rule."` |

#### Working agy configuration files

Workspace hook file (`.agents/hooks.json` in workspace directory):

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
            "command": "python3 -I /home/russ/.cache/dcfs/probes/agy/hook.py",
            "timeout": 30
          }
        ]
      }
    ]
  }
}
```

PreToolUse hook script (`/home/russ/.cache/dcfs/probes/agy/hook.py`):

```python
import json, os, sys

raw = sys.stdin.read()
data = json.loads(raw) if raw else {}
tool_call = data.get("toolCall") or {}
args = tool_call.get("args") or {}
cmd = args.get("CommandLine") or ""

if "PROBE_FORBIDDEN" in cmd or "PROBE_FORBIDDEN" in raw:
  res = {
      "decision": "deny",
      "reason": "Forbidden command PROBE_FORBIDDEN detected by hook",
  }
else:
  res = {"decision": "allow"}

sys.stdout.write(json.dumps(res) + "\n")
sys.exit(0)
```

### 9.2 Probe 2 (OpenCode)

**Question:** Does a plugin load and can its `tool.execute.before` refuse a bash
command when foreman's environment is used?

**Answer:** A plugin loads and its `execute.before` hook refuses shell commands
across all four configurations, provided that foreman's `--standalone` mode is
used for custom directories and `OPENCODE_CONFIG_CONTENT` plugin entries point
to a directory containing the plugin module.

| Run | Configuration | Hook or plugin ran | Command executed | How the refusal appeared |
|---|---|---|---|---|
| (a) | Plain (`.opencode/plugins/guard.js`) | Yes (`guard.log`) | No | `tool_use` event with `state.status: "error"`, `state.error: "PROBE_FORBIDDEN command denied by guard plugin"` |
| (b) | `OPENCODE_DISABLE_PROJECT_CONFIG=1` | Yes (`guard.log`) | No | Same `tool_use` error event: `state.status: "error"`, `state.error: "PROBE_FORBIDDEN command denied by guard plugin"` (`.opencode/plugins/` remains active) |
| (c) | (b) + `OPENCODE_CONFIG_DIR=.../alt_config` (`alt_config/plugins/guard.js`) | Yes (`guard.log`) in standalone mode | No | Same `tool_use` error event: `state.status: "error"`, `state.error: "PROBE_FORBIDDEN command denied by guard plugin"` |
| (d) | (b) + `OPENCODE_CONFIG_CONTENT` with `"plugin": [".../guard_plugin_dir"]` | Yes (`guard.log`) | No | Same `tool_use` error event: `state.status: "error"`, `state.error: "PROBE_FORBIDDEN command denied by guard plugin"` |

#### Working OpenCode plugin configuration files

Plugin implementation (`guard.js` / `index.js`):

```javascript
import fs from "fs";

const logFile = "/home/russ/.cache/dcfs/probes/opencode/guard.log";
function log(msg) {
  try {
    fs.appendFileSync(logFile, msg + "\n");
  } catch (e) {}
}

export default {
  id: "guard",
  async setup(ctx) {
    log("SETUP_CALLED");
    ctx.tool.hook("execute.before", async (a) => {
      log("HOOK_EXECUTE_BEFORE: " + JSON.stringify(a));
      const cmd =
        a?.input?.command || a?.input?.cmd || JSON.stringify(a?.input || {});
      if (cmd.includes("PROBE_FORBIDDEN")) {
        log("REFUSING_COMMAND: " + cmd);
        throw new Error("PROBE_FORBIDDEN command denied by guard plugin");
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

### 9.3 Probe 3 (Stream format of refusals and allowed calls)

**Question:** How does a tool refusal appear in the event stream for agy and
OpenCode compared to an allowed tool execution?

**Answer:** An agy refusal emits a `step_update` event with `state: "ERROR"`,
`step_type: "tool"`, and `tool_info.error.message` naming the pre-tool hook or
permission failure; OpenCode emits a `tool_use` event with
`state.status: "error"` and `state.error` naming the error thrown by the plugin.

| Run | Configuration | Hook or plugin ran | Command executed | How the refusal appeared |
|---|---|---|---|---|
| agy-refused | PreToolUse hook returning `deny` | Yes | No | `step_update` with `state: "ERROR"`, `step_type: "tool"`, `tool_info.error.message: "tool call denied by pre-tool hook: Forbidden command PROBE_FORBIDDEN detected by hook"` |
| agy-allowed | Allowed command (`echo PROBE_ALLOWED`) | Yes | Yes | `step_update` with `state: "DONE"`, `step_type: "tool"`, `tool_info.output: "Command exited with code 0.\n\nCommand output:\nPROBE_ALLOWED\r\n"` |
| opencode-refused | Guard plugin throwing Error | Yes | No | `tool_use` event with `state.status: "error"`, `state.error: "PROBE_FORBIDDEN command denied by guard plugin"` |
| opencode-allowed | Allowed command (`echo PROBE_ALLOWED`) | Yes | Yes | `tool_use` event with `state.status: "completed"`, `state.output: "PROBE_ALLOWED\n"` |

Recorded testdata files:
- `tools/agents/testdata/guard_probe_agy_refused.jsonl`
- `tools/agents/testdata/guard_probe_agy_allowed.jsonl`
- `tools/agents/testdata/guard_probe_opencode_refused.jsonl`
- `tools/agents/testdata/guard_probe_opencode_allowed.jsonl`

### 9.4 What could not be determined

1. In `agy`, whether a `command(prefix)` permission rule without `regex:` can
   perform substring matching within an argument token without whitespace
   boundaries; `command(echo PROBE_FORBIDDEN)` did not match
   `echo PROBE_FORBIDDEN_1`, whereas exact `command(echo PROBE_FORBIDDEN_1)`
   and regex `command(regex:echo PROBE_FORBIDDEN.*)` both matched and blocked.
2. In `OpenCode`, whether a non-standalone client connecting to an already
   running background service daemon can dynamically force the daemon to load
   plugins from an ad-hoc `OPENCODE_CONFIG_DIR` without restarting the daemon
   process (`foreman` circumvents this by passing `--standalone`).



