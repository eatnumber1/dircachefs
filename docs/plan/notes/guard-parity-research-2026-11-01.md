# Guard and gate parity across Claude Code, OpenCode, and `agy` (2026-11-01)

Question (russ, 2026-11-01): "We need feature parity across model providers. So
if we have guards and gates, they need to work across everything. (opencode,
claude code, agy)".

This note inventories every guard and gate in the repository today and which CLI
enforces it (Section 1), documents what OpenCode, `agy`, and Claude Code offer
in their own documentation and CLI interfaces (Section 2), and evaluates which
Claude-only or partial guards can be enforced by the lane sandbox environment
versus requiring a per-CLI hook (Section 3).

---

## 1. Inventory of repository guards and gates

### 1.1 `tools/agents/bash_guard.py` (`PreToolUse` hook)

`tools/agents/bash_guard.py:1-769` is a `PreToolUse` hook wired only in
`.claude/settings.json:24-37` with `"matcher": "Bash|Monitor"`. In
`tools/agents/bash_guard.py:569` (`COMMAND_TOOLS = ("Bash", "Monitor")`), it
inspects `tool_input.command` (`tools/agents/bash_guard.py:673-678`), parses
shell tokens with `shlex` (`tools/agents/bash_guard.py:114-127`), recurses into
`bash -c`, `sh -c`, and `eval` (`tools/agents/bash_guard.py:378-396`), and
returns `permissionDecision: "deny"` with a one-paragraph `RULE_SUMMARY`
(`tools/agents/bash_guard.py:45-56,572-579`). Neither OpenCode nor `agy` reads
`.claude/settings.json` or invokes `bash_guard.py`.

1. **`rule-no-pkill-self`** (`docs/rules/agents/no-pkill-self.md`,
   `tools/agents/bash_guard.py:61-65,266-317,611`): Refuses `pgrep` or `pkill`
   with `-f` or `--full` (without `-x` or `--exact`) when the pattern matches
   the full command string (`re.search(pattern, command)` or Invalid regex),
   because `pgrep -f` / `pkill -f` matches the shell executing the command line
   itself.
2. **`rule-cd-into-lane`** (`docs/rules/agents/cd-into-lane.md`,
   `tools/agents/bash_guard.py:66-68,253-264,368-375,624-625`): When the agent
   is a lane agent (`CLAUDE_PROJECT_DIR` contains `/lanes/lane-` or hook input
   has `agent_id`, `tools/agents/bash_guard.py:659-665`), tracks `cd` changes
   across a compound command and refuses `bazel` or `bazelisk` (direct or via
   `bazel_gate.py`) if the resolved working directory is in the main checkout.
3. **`rule-no-bazel-run-fast`** (`docs/rules/process/no-bazel-run-fast.md`,
   `tools/agents/bash_guard.py:69-71,345-366,612`): Refuses `bazel run` (direct
   or via `bazel_gate.py`) when `--config=fast` or `--config fast` appears
   before the `--` argument separator, because `fast` is a test-only config that
   triggers an analysis cache discard and full rebuild on `bazel run`.
4. **`rule-no-reset-hard-dirty`** (`docs/rules/process/no-reset-hard-dirty.md`,
   `tools/agents/bash_guard.py:72-74,99-101,399-415,635-645`): Refuses
   `git reset --hard` when `git status --porcelain --untracked-files=no` in the
   effective target repository is non-empty and no earlier simple command in the
   same shell invocation was a git state cleaner (`checkout`, `commit`, `reset`,
   `restore`, `stash`, or `switch`).
5. **`rule-no-pipe-bazel`** (`docs/rules/process/no-pipe-bazel.md`,
   `tools/agents/bash_guard.py:75-77,435-449,601-603`): Refuses a pipeline where
   a `bazel` or `bazelisk` command pipes into `tail`, `head`, or `grep` and is
   followed by `&&`, unless `set -o pipefail` or `set -eo pipefail` appeared
   earlier in the command line.
6. **`rule-parallelism-and-budget`**
   (`docs/rules/process/parallelism-and-budget.md`,
   `docs/rules/process/every-bazel-client-through-the-gate.md`,
   `tools/agents/bash_guard.py:78-80,327-339,614-622`): Refuses any `bazel` or
   `bazelisk` invocation not wrapped in `python3 -I tools/agents/bazel_gate.py`
   unless its subcommand is in `bazel_gate.UNMETERED` (`query`, `cquery`,
   `aquery`, `info`, `shutdown`, `version`, `help`, `license`, `clean`, `dump`,
   `canonicalize-flags`, `mod`, `fetch`, `vendor`;
   `tools/agents/bazel_gate.py:37-40`).
7. **`rule-no-bash-bazel-cache`**
   (`docs/rules/process/no-bash-bazel-cache.md`,
   `tools/agents/bash_guard.py:81-83,481-563,589-599,607-610`): Refuses any
   shell command (other than `cd` or `bazel`/`bazelisk` arguments, while still
   checking redirections on `bazel` commands and inner `sh -c`/`bash -c`/`eval`
   scripts) whose arguments, redirections, or effective `cwd` reference
   `~/.cache/bazel` or path component `bazel-testlogs`. Agents must use `Read`
   or `Grep` instead.
8. **Orchestrator moment checklist injection**
   (`docs/rules/agents/end-of-work-checklists.md`,
   `docs/rules/checklist-orchestrator.md`,
   `tools/agents/bash_guard.py:647,688-765`): When a command invokes
   `foreman.py` or `opencode run --session` (`before-dispatch`),
   `merge_lane.py` (`before-merge`), or `kill`/`pkill` (`before-stop`), returns
   `hookSpecificOutput.additionalContext` containing the matching section of
   `docs/rules/checklist-orchestrator.md`.

### 1.2 Tool allowlists, path permissions, and F293 containment

`APPROVED_READ_TREES` (`tools/agents/foreman.py:188-192`) defines the eight
external trees a worker may read: `~/.cache/bazel` and
`~/Sources/{linux,libfuse,mergerfs,liburing,systemd,zfs,qemu}`.

* **Claude Code**:
  * `.claude/settings.json:2-23` grants `Read(<tree>/**)` and denies
    `Edit(<tree>/**)` for those eight trees.
  * `foreman.claude_command` (`tools/agents/foreman.py:1840-1906`) runs write
    jobs with `--permission-mode acceptEdits`, `--permission-prompts none`, and
    `--allowedTools Bash,Read,Edit,Write,Glob,Grep,NotebookEdit,WebFetch,WebSearch,Monitor`
    (`CLAUDE_WRITE_TOOLS`, `tools/agents/foreman.py:133-134`). As documented in
    `tools/agents/foreman.py:124-132` and `tools/agents/README.md:2327-2340`,
    `acceptEdits` auto-approves file edits and filesystem commands (`mkdir`,
    `touch`, `rm`, `rmdir`, `mv`, `cp`, `sed`) inside the working directory
    (the lane), while `Bash` in `--allowedTools` pre-approves arbitrary shell
    commands without confining `Bash` to the lane.
  * Read-only surveys and reviews (`tools/agents/foreman.py:138,1887-1900`,
    `run_claude_review` at `tools/agents/foreman.py:3145-3163`) run with
    `--permission-mode dontAsk`, `--permission-prompts none`,
    `--tools Read,Glob,Grep,WebFetch,WebSearch`,
    `--allowedTools Read,Glob,Grep,WebFetch,WebSearch`, and
    `--strict-mcp-config` (plus `--add-dir <lane>` when a review runs from
    `$DCFS_MAIN_REPO`, `tools/agents/foreman.py:3121-3124,3161-3162`).
* **OpenCode**:
  * `.opencode/opencode.jsonc:7-28` configures `permission.external_directory`
    allows and `permission.edit` denies for the eight trees in interactive runs,
    but `foreman.opencode_env` (`tools/agents/foreman.py:179,702-721`) strips
    `OPENCODE_CONFIG` and `OPENCODE_CONFIG_DIR`, sets
    `OPENCODE_DISABLE_PROJECT_CONFIG=1`, and injects `OPENCODE_CONFIG_CONTENT`
    built by `foreman.opencode_config` (`tools/agents/foreman.py:750-803`,
    `tools/agents/README.md:2491-2528`).
  * `opencode_config` sets `"*": "ask"`, allows `read`, `grep`, `glob`, `list`
    (`OPENCODE_READ_TOOLS`, `tools/agents/foreman.py:185`), and denies
    `webfetch`, `websearch`, `task`, `execute`, `question`, `skill`, and
    `todowrite` (`OPENCODE_DENIED`, `tools/agents/foreman.py:173-174`).
  * For write runs (`tools/agents/foreman.py:765-790`), `external_directory` is
    `{"*": "deny", "<tree>/**": "allow"}` for the eight approved read trees;
    `edit` is `{"*": "allow", "/**": "deny", "../**": "deny"}` (F293: OpenCode
    matches in-lane paths relative to `cwd`/`PWD` and out-of-lane paths as
    absolute, so `"/**": "deny"` and `"../**": "deny"` after `"*": "allow"`
    deny every `edit`, `write`, `patch`, `multiedit`, and `apply_patch` outside
    the lane); and `bash` is `"allow"` (no command-level guard).
  * For read-only runs (`tools/agents/foreman.py:762-764`),
    `external_directory` is `"allow"`, `edit` is `"deny"`, and `bash` is
    `"deny"`.
  * After each OpenCode turn, `opencode_directory_error`
    (`tools/agents/foreman.py:724-747,4420-4425`) runs
    `opencode session export <id>` and fails the run if
    `info.location.directory` differs from `realpath(lane)`.
* **`agy` (Antigravity CLI)**:
  * `foreman.agy_command` (`tools/agents/foreman.py:1938-1963`) and
    `foreman_session.agy_command` (`tools/agents/foreman_session.py:114-131`)
    launch write workers and orchestrator sessions with
    `--dangerously-skip-permissions`, which auto-approves all tool calls without
    path or command restrictions.
  * Read-only stream jobs pass `--mode plan` without
    `--dangerously-skip-permissions` (`tools/agents/foreman.py:1950-1960`), and
    one-shot reviews (`run_review`, `tools/agents/foreman.py:3046-3056`) run
    `agy -p <prompt> --model <M> --mode plan --output-format json` while the
    review prompt instructs the agent to run `git diff`
    (`tools/agents/foreman.py:2950-2954`).

### 1.3 Stop-on-denial, run-level guards, and host gates

* **Stop on permission denial** (`docs/rules/process/stop-on-denial.md`):
  * **Claude Code**: `ClaudeSession.turn` (`tools/agents/foreman.py:2371-2379`)
    and `run_claude_review` (`tools/agents/foreman.py:3218-3226`) inspect each
    stream event with `claude_denials_in` (`tools/agents/foreman.py:394-427`)
    and kill the CLI immediately on `system/permission_denied` or a tool-result
    `permission_decision.decision == "reject"`.
  * **OpenCode**: `run_opencode` (`tools/agents/foreman.py:2657-2663`) and
    `run_opencode_review` (`tools/agents/foreman.py:3288-3293`) inspect each
    event with `opencode_denials` (`tools/agents/foreman.py:820-845`) and kill
    the process on `Permission denied:`, `Unable to load skill`, or
    `cannot ask the user for permission`.
  * **`agy`**: Not enforced (`run_stream_session`,
    `tools/agents/foreman.py:2808-2857`, has no denial detector, and write runs
    pass `--dangerously-skip-permissions`).
* **F293 brief target refusal** (`brief_main_target`,
  `tools/agents/foreman.py:1278-1299,3961-3966`;
  `tools/agents/README.md:2658-2665`): Before dispatching any write run (all
  three CLIs), `foreman` refuses (exit 2) if the prompt contains an absolute or
  `~/` path that resolves under the main checkout outside `<main>/lanes/` and
  outside `APPROVED_READ_TREES`.
* **F293 main-checkout-clean check** (`main_checkout_dirt`,
  `tools/agents/foreman.py:1302-1324,3967-3970,4614-4625`;
  `tools/agents/README.md:2666-2674`): Before and after every run (all three
  CLIs), `foreman` runs `git -C <main> status --porcelain`. It refuses to
  dispatch (exit 2) if `main` is already dirty and fails the run (exit 1) if
  `main` became dirty during the run. This detects post-hoc dirt on `main`
  rather than preventing writes during the turn.
* **Worker scratch `TMPDIR`** (`docs/rules/process/worker-readable-scratch.md`,
  `worker_env` at `tools/agents/foreman.py:645-654`): Sets
  `TMPDIR=<lane>/.review/tmp` across all three CLIs so child processes using
  `$TMPDIR` stay inside the lane.
* **Branch & F-number & deciding-review dispatch gates** (`check_git_branch` at
  `tools/agents/foreman.py:1364-1403,4177-4188,4953-4964`; `f_number_problem` at
  `tools/agents/foreman.py:1326-1358,4903-4906`; `deciding_refusal` at
  `tools/agents/foreman.py:345-376,4889-4895`): Enforced by `foreman` before
  dispatch across all three CLIs.
* **Provider, paid-API, and quota gates** (`paid_api_refusal`,
  `forbidden_answer_error`, `claude_quota_refusal`, `quota_refusal`,
  `go_quota_refusal`, `plus_quota_refusal`, `go_reserve_refused`,
  `tools/agents/foreman.py:597-643,1488-1684,3972-4175`): Enforced by `foreman`
  before dispatch for the respective backend/provider.
* **Completion sentinel (`JOB-COMPLETE`) and background task wait**
  (`docs/rules/process/foreground-commands.md`,
  `tools/agents/foreman.py:242-248,2340-2438,2696-2697,2823-2876`): All three
  CLIs require `JOB-COMPLETE` on the final line; only `ClaudeSession` tracks
  `system/task_started` and `system/task_notification` events to hold follow-up
  turns while background tasks are running (`tools/agents/foreman.py:2398-2430`).
* **Post-worker history gate** (`run_history_checks`,
  `tools/agents/foreman.py:3543-3619`): In orchestrator mode (`--step` +
  `--branch`), runs `.github/ci/commit_subjects.sh` and `//tools:test_first_tool`
  inside `<lane>.gate` after any worker finishes.
* **`bazel_gate.py` host-wide slot gate and pre-merge evidence**
  (`tools/agents/bazel_gate.py:1-800`): When invoked, acquires 1 or 2 of 4
  shared units on `/tmp/opencode/dcfs-bazel-slots` (`flock`,
  `tools/agents/bazel_gate.py:42-60,342-409`), injects `--jobs`,
  `--local_resources=cpu=`, and `--local_test_jobs`
  (`tools/agents/bazel_gate.py:452-462`), refuses nested gate calls when
  `DCFS_GATE_CLAIM` is already held (`tools/agents/bazel_gate.py:218-279`),
  refuses a `PATH` wrapper script that would re-invoke `bazel_gate`
  (`looping_wrapper`, `tools/agents/bazel_gate.py:125-156,628-631`), and writes
  `premerge/<tree>.json` plus diff-coverage records on
  `bazel test --config=presubmit //...`. However, only Claude's `bash_guard.py`
  forces the agent to call `bazel_gate.py` instead of bare `bazel`.
* **`merge_lane.py` landing gates** (`tools/agents/README.md:426-709`): Checks
  main cleanliness, fast-forward ancestry, F218 gate-source blob identity with
  `refs/heads/main`, `commit_subjects.sh`, `repo_shape.py`, broken-main target
  intersection, and `premerge/<tree>.json` regardless of which CLI produced the
  branch.

### 1.4 Other agent-breakable rules in `docs/rules/agents/` and `docs/rules/process/`

Several rules in `docs/rules/agents/` and `docs/rules/process/` can be broken by
an agent during a turn because no CLI hook or OS guard blocks the action today:

* **Stay in lane / do not modify reference trees / no host installs**
  (`docs/rules/process/stay-in-lane.md:1-16`,
  `docs/rules/process/dont-modify-linux.md:1-18`,
  `docs/rules/process/no-host-installs.md:1-35`): A shell command (`cp`,
  `sed -i`, `git`, `pip install`, `>`) can write to `$DCFS_MAIN_REPO`, sibling
  lanes, `~/Sources/linux`, or `~/.local` on all three CLIs.
* **Never push or publish** (`docs/rules/process/never-push.md:1-16`,
  `docs/rules/agents/commit-to-main.md:1-17`): No CLI hook or credential guard
  refuses `git push`, `gh pr create`, or outbound email.
* **No orphaned polling loops** (`docs/rules/agents/no-polling-loops.md:1-21`):
  No CLI hook blocks a background `while ...; do sleep; done` loop that outlives
  its parent command when the run ends without PID namespace teardown.
* **Keep the lane's Bazel server warm**
  (`docs/rules/process/lane-bazel-server-stays.md:1-18`): `bazel_gate.UNMETERED`
  permits `bazel shutdown` and `bazel clean` (`tools/agents/bazel_gate.py:37-40`),
  so no guard prevents a worker from shutting down or cleaning its lane's Bazel
  server.
* **Do not use worktree isolation / keep notes in the repo / use Edit tool**
  (`docs/rules/agents/lane-checkouts.md:1-18`,
  `docs/rules/agents/repo-is-the-notebook.md:1-17`,
  `docs/rules/process/edit-tool-not-scripts.md:1-22`): Unchecked at runtime on
  all three CLIs.
* **Russ-gated files and frozen `foreman.py`**
  (`docs/rules/process/russ-gated-files.md:1-60`,
  `docs/rules/process/foreman-py-freeze.md:1-22`): `//tools:gated_files_tool`
  enforces `tools/gated_files.txt` at merge time across all CLIs, while the
  `foreman.py` feature freeze is enforced only by review.

### 1.5 Summary table: guard parity today

| Guard / Gate | What it prevents | Claude Code | OpenCode | `agy` |
|---|---|---|---|---|
| `bash_guard`: `rule-no-pkill-self` | `pgrep -f` / `pkill -f` matching and killing the agent's own shell | Enforced (`PreToolUse` hook) | None (prompt only) | None (prompt only) |
| `bash_guard`: `rule-cd-into-lane` | Running `bazel` from the main checkout instead of the lane | Enforced (`PreToolUse` hook) | None (prompt only) | None (prompt only) |
| `bash_guard`: `rule-no-bazel-run-fast` | `bazel run --config=fast` discarding the analysis cache | Enforced (`PreToolUse` hook) | None (prompt only) | None (prompt only) |
| `bash_guard`: `rule-no-reset-hard-dirty` | `git reset --hard` destroying uncommitted tracked work | Enforced (`PreToolUse` hook) | None (prompt only) | None (prompt only) |
| `bash_guard`: `rule-no-pipe-bazel` | `bazel \| head/tail/grep && ...` without `pipefail` hiding failure | Enforced (`PreToolUse` hook) | None (prompt only) | None (prompt only) |
| `bash_guard`: `rule-parallelism-and-budget` | Running heavy `bazel` outside `tools/agents/bazel_gate.py` | Enforced (`PreToolUse` hook) | None (prompt only) | None (prompt only) |
| `bash_guard`: `rule-no-bash-bazel-cache` | Reading `~/.cache/bazel` or `bazel-testlogs` via Bash instead of `Read`/`Grep` | Enforced (`PreToolUse` hook) | None (prompt only) | None (prompt only) |
| `bash_guard`: orchestrator checklists | Dispatching, merging, or killing without reading `checklist-orchestrator.md` | Enforced (`additionalContext`) | None | None |
| Edit tool confinement to lane (F293) | `Edit`/`Write`/`patch` modifying main checkout, other lanes, or external trees | Partial (`acceptEdits` + `.claude/settings.json` deny 8 trees; no explicit deny on main/other lanes) | Enforced (`edit`: `"*": "allow"`, `"/**": "deny"`, `"../**": "deny"`) | None (`--dangerously-skip-permissions`) |
| External directory read boundary | Reading outside the lane and the 8 `APPROVED_READ_TREES` | Partial (`.claude/settings.json` allows 8 trees; `Bash` unrestricted) | Enforced for `read`/`glob`/`grep`/`list` (`external_directory`); `bash` unrestricted | None (`--dangerously-skip-permissions`) |
| Bash filesystem write confinement | Shell commands (`cp`, `sed -i`, `git`, `>`) mutating main, other lanes, or host | None (`Bash` in `--allowedTools`) | None (`bash: "allow"` on write runs) | None (`--dangerously-skip-permissions`) |
| Outbound `git push` / `gh pr` / host installs | Pushing, opening PRs, or installing packages outside `~/.cache/dcfs` | None (prompt only) | None (prompt only) | None (prompt only) |
| Orphaned background polling loops | Background shell loops outliving the worker run | None (prompt only) | None (prompt only) | None (prompt only) |
| Read-only review/survey mode | Reviewer or survey agent editing files or running write commands | Enforced (`dontAsk` + read-only `--tools`) | Enforced (`edit: "deny"`, `bash: "deny"`) | Partial (`--mode plan`, prompt tells reviewer to run `git diff`) |
| Stop on permission denial | Agent working around a denied tool call instead of stopping | Enforced (`claude_denials_in` kills CLI) | Enforced (`opencode_denials` kills CLI) | None (no denial parser; write runs skip permissions) |
| Session directory drift check | Agent session operating with a root directory outside its lane | `rule-cd-into-lane` checks `bazel` cwd | Post-turn `opencode_directory_error` | None |
| F293 brief target & main-dirty checks | Prompt targeting main; main dirty before or after a worker run | Enforced (`foreman.py`) | Enforced (`foreman.py`) | Enforced (`foreman.py`) |
| Dispatch, history, and merge gates | Dirty branch reuse, unissued F-number, bad commit subjects, missing test evidence | Enforced (`foreman.py`, `merge_lane.py`) | Enforced (`foreman.py`, `merge_lane.py`) | Enforced (`foreman.py`, `merge_lane.py`) |

---

## 2. What each CLI offers in its own documentation

Docs reached: `https://opencode.ai/docs/permissions/`,
`https://opencode.ai/docs/plugins/`, `https://opencode.ai/docs/config/`,
`https://opencode.ai/docs/agents/`, `https://opencode.ai/docs/mcp-servers/`,
`https://opencode.ai/docs/cli/`, `https://antigravity.google/docs/hooks`,
`https://antigravity.google/docs/permissions`,
`https://antigravity.google/docs/sandbox`,
`https://antigravity.google/docs/settings`,
`https://code.claude.com/docs/en/permissions`,
`https://code.claude.com/docs/en/hooks`, and
`https://code.claude.com/docs/en/settings`, plus local `--help` output from
`opencode`, `agy`, and `claude`. All twelve documentation pages above were
reached directly (the path `/docs/cli-commands` on `antigravity.google` is not a
published page; CLI commands and flags are documented under `/docs/settings` and
`agy --help`).

### 2.1 OpenCode (`opencode`)

* **Permissions (`permission` key)**:
  * In `https://opencode.ai/docs/permissions/`, "OpenCode uses the permission
    config to decide whether a given action should run automatically, prompt
    you, or be blocked." Each rule resolves to `"allow" — run without approval`,
    `"ask" — prompt for approval`, or `"deny" — block the action`.
  * Evaluation order (`https://opencode.ai/docs/permissions/`): "Rules are
    evaluated by pattern match, with the last matching rule winning." Patterns
    use `*` (zero or more characters) and `?` (one character).
  * Keys (`https://opencode.ai/docs/permissions/`): `read`, `edit` ("all file
    modifications (covers edit, write, patch)"), `glob`, `grep`, `bash`
    ("running shell commands (matches parsed commands like git status
    --porcelain)"), `task`, `todowrite`, `skill`, `lsp`, `question`,
    `webfetch`, `websearch`, `external_directory` ("triggered when a tool
    touches paths outside the project working directory"), and `doom_loop`.
  * `permission.bash` supports object syntax mapping command patterns to
    `"allow"`, `"ask"`, or `"deny"`, such as `"git push *": "deny"`
    (`https://opencode.ai/docs/permissions/`). However, static wildcard patterns
    cannot express context-dependent checks in `bash_guard.py` (such as testing
    whether a `pgrep -f` regex matches the full command string, tracking `cd`
    across compound commands, checking whether `git status --porcelain` is
    dirty before `git reset --hard`, or checking whether `set -o pipefail`
    preceded a pipeline).
* **Plugins and hooks (`tool.execute.before`)**:
  * In `https://opencode.ai/docs/plugins/`, "Plugins allow you to extend
    OpenCode by hooking into various events and customizing behavior."
    Supported tool events include `tool.execute.before`, `tool.execute.after`,
    `shell.env`, `permission.asked`, and `permission.replied`.
  * **Can a plugin refuse or rewrite a bash command?** Yes. In
    `https://opencode.ai/docs/plugins/`, a `tool.execute.before` handler
    receives `(input, output)` where `input.tool` names the tool (e.g. `"bash"`
    or `"read"`) and `output.args` holds its arguments (`output.args.command`
    for `bash`). The docs show two mechanisms: mutating `output.args.command`
    in place (`output.args.command = escape(output.args.command)`) and throwing
    `new Error("Do not read .env files")` when `input.tool === "read"`. A plugin
    can therefore invoke `tools/agents/bash_guard.py` (or implement its checks)
    on `output.args.command` inside `tool.execute.before` and throw `new Error`
    on a violation.
* **Where plugins and config are loaded, and `OPENCODE_DISABLE_PROJECT_CONFIG`**:
  * In `https://opencode.ai/docs/plugins/`, local plugins are loaded from
    `.opencode/plugins/` (project-level) and `~/.config/opencode/plugins/`
    (global), and npm plugins from the `"plugin"` array in `opencode.json`.
  * In `https://opencode.ai/docs/config/`, "Configuration files are merged
    together, not replaced." The documented load order is: (1) remote
    `.well-known/opencode`, (2) global `~/.config/opencode/opencode.json`,
    (3) `OPENCODE_CONFIG`, (4) project `opencode.json`, (5) `.opencode`
    directories (`agents`, `commands`, `plugins`), (6) `OPENCODE_CONFIG_CONTENT`
    ("Inline config (OPENCODE_CONFIG_CONTENT env var) - runtime overrides"),
    and (7) system managed config (`/etc/opencode/` on Linux).
  * In `https://opencode.ai/docs/cli/`, `OPENCODE_DISABLE_PROJECT_CONFIG` is
    documented as "Disable project configuration and project instruction files",
    `OPENCODE_PURE` / `--pure` as "Run without external plugins", and
    `OPENCODE_PERMISSION` as "Inlined json permissions config".
  * In `https://opencode.ai/docs/config/`, `OPENCODE_CONFIG_DIR` specifies a
    custom directory that "will be searched for agents, commands, modes, and
    plugins just like the standard .opencode directory". Whether
    `OPENCODE_DISABLE_PROJECT_CONFIG=1` also suppresses `.opencode/plugins/` is
    UNKNOWN from the documentation alone, but `foreman.opencode_env`
    (`tools/agents/foreman.py:702-721`) can either set `OPENCODE_CONFIG_DIR` to
    a controlled directory containing `plugins/` or place the guard plugin in
    `~/.config/opencode/plugins/`.
* **Agents and MCP**:
  * In `https://opencode.ai/docs/agents/`, built-in primary agents are `build`
    and `plan` ("By default, Plan: Denies file edits, writes, and patches
    except Markdown plan files" and "Does not restrict the bash tool"), and
    built-in subagents are `general` and `explore` ("A fast, read-only agent
    for exploring codebases. Cannot modify files"). Custom agents can be
    defined in `opencode.json` under `"agent"` or in Markdown files under
    `.opencode/agents/`.
  * In `https://opencode.ai/docs/mcp-servers/`, MCP servers are configured under
    `"mcp"` in `opencode.json`, and their tools can be disabled via glob
    patterns such as `"mymcpservername_*": false`.

### 2.2 Antigravity CLI (`agy`)

* **CLI invocation note (`agy --help` vs `agy -p --help`)**:
  * In `agy --help`, `-p, --print [prompt]` takes an optional prompt string
    ("Print response and exit (non-interactive mode)"), so passing
    `agy -p --help` treats `"--help"` as the prompt text rather than printing
    help (`docs/rules/process/agy-invocation.md:25-27`). All CLI flags appear
    in `agy --help`.
* **Hooks (`hooks.json` and `PreToolUse`)**:
  * **Does `agy` have a tool-call hook?** Yes. In
    `https://antigravity.google/docs/hooks`, "Hooks intercept agent actions
    right before or immediately after execution." Supported events are
    `SessionStart`, `PreToolUse` ("Fires before a tool is executed"),
    `PostToolUse`, `PreInvocation`, `PostInvocation`, and `Stop`.
  * **Where hooks are configured**: In `https://antigravity.google/docs/hooks`,
    hooks are loaded from `<workspace>/.agents/hooks.json` (workspace level),
    `~/.gemini/config/hooks.json` (global level), or an installed plugin's
    `hooks.json`. Crucially, "Hooks in ~/.gemini/antigravity-cli/settings.json
    aren’t loaded", and `https://antigravity.google/docs/settings` reiterates:
    "Hooks don’t go in settings.json: the CLI keeps a hooks key there but never
    loads it."
  * **`PreToolUse` input/output contract**: In
    `https://antigravity.google/docs/hooks`, a `PreToolUse` command hook
    matches tool names via regex in `"matcher"` (such as `"run_command"` for
    shell commands, or `"write_to_file|replace_file_content|multi_replace_file_content"`).
    It receives JSON on `stdin` with `toolCall.name` and `toolCall.args` (for
    `run_command`, `CommandLine`, `Cwd`, and `WaitMsBeforeAsync`) plus
    `workspacePaths`, and writes JSON to `stdout` with `"decision"` set to
    `"allow"`, `"auto_approve"`, `"deny"` ("Hard blocks execution immediately"),
    `"ask"`, `"force_ask"`, or `"deny_unless_prior_grant"`, an optional
    `"reason"`, and an optional `"overwrite"` object merged into
    `toolCall.args`.
* **Permission and policy settings (`settings.json` and `--settings`)**:
  * In `https://antigravity.google/docs/permissions`, "Every sensitive
    operation the agent performs is represented as a permission resource
    formatted as action(target)." Rules live in
    `~/.gemini/antigravity-cli/settings.json` (or per-session via
    `--settings <file-or-json>`, `agy --help`) under `"permissions"` with
    `"allow"`, `"ask"`, and `"deny"` arrays.
  * Precedence (`https://antigravity.google/docs/permissions`): "Conflicting
    rules are strictly evaluated in priority order: Deny > Ask > Allow."
  * Supported CLI actions (`https://antigravity.google/docs/permissions`):
    `read_file(/path)`, `write_file(/path)`, `read_url(domain)`,
    `execute_url(domain)`, `command(prefix)` or `command(regex:pattern)`,
    `unsandboxed(...)` (business/enterprise accounts only), and
    `mcp(server/tool)`.
  * In `https://antigravity.google/docs/settings`, `allowNonWorkspaceAccess`
    defaults to `off` ("lets the agent read and edit files outside your
    workspace folders, subject to your Tool Permission, Agent Mode, and
    permission rules. Set to off by default for safety").
* **Execution modes, sandbox, and `--dangerously-skip-permissions`**:
  * Execution modes (`--mode <mode>` or `"agentMode"`,
    `https://antigravity.google/docs/settings`): `default`, `accept-edits`
    ("Automatically approves workspace file edits and creations"), `auto`
    ("Automatically approves workspace file edits, runs terminal commands
    inside the terminal sandbox by default"), and `plan` ("Prepends /plan so
    the agent analyzes the codebase and outlines a plan before making edits").
  * Terminal sandbox (`--sandbox` or `"enableTerminalSandbox": true`,
    `https://antigravity.google/docs/sandbox`): "With the terminal sandbox
    enabled, Antigravity CLI executes commands inside an OS-level isolation
    boundary." On Linux, "Kernel namespaces isolate the filesystem, hide host
    processes, and cut off networking." Furthermore, "Workspace folders and
    paths allowed under write_file are mounted read-write. Paths allowed under
    read_file are mounted read-only, on top of the default system mounts. Denied
    paths are blocked, and everything else is inaccessible", and "Sandboxed
    commands run without network access by default."
  * What `--dangerously-skip-permissions` turns off: `agy --help` defines it as
    "Auto-approve all tool permission requests without prompting". In
    `https://antigravity.google/docs/permissions`, "strict and always-proceed
    (--dangerously-skip-permissions) take precedence over auto mode", and
    `https://antigravity.google/docs/settings` defines `always-proceed` as:
    "Runs terminal commands, web requests, and MCP tools without prompting,
    except actions that match an ask or deny rule (highest risk, use with
    caution; overrides auto mode)." Whether `--dangerously-skip-permissions`
    in headless `-p` mode still enforces `permissions.deny` rules and
    `.agents/hooks.json` `PreToolUse` `"deny"` decisions—or whether `foreman`
    should instead pass `--mode accept-edits --settings <json>` without
    `--dangerously-skip-permissions`—is UNKNOWN from the documentation alone.

### 2.3 Claude Code (`claude`, baseline)

* **Permissions and modes (`https://code.claude.com/docs/en/permissions`)**:
  * "Rules are evaluated in order: deny, then ask, then allow. The first match
    in that order determines the outcome, and rule specificity doesn’t change
    the order." Rules use `Tool` or `Tool(specifier)` syntax (`Bash`, `Read`,
    `Edit`, `WebFetch`, `MCP`, `Agent`, `Cd`).
  * Permission modes (`--permission-mode`,
    `https://code.claude.com/docs/en/permissions`): `default`, `acceptEdits`
    ("Automatically accepts file edits and common filesystem commands such as
    mkdir, touch, mv, and cp for paths in the working directory or
    additionalDirectories"), `plan`, `auto`, `dontAsk` ("Auto-denies every
    call that would otherwise prompt"), and `bypassPermissions`.
* **Hooks (`https://code.claude.com/docs/en/hooks`)**:
  * "Hooks are user-defined shell commands, HTTP endpoints, MCP tool calls, LLM
    prompts, or subagents that execute automatically at specific points in
    Claude Code’s lifecycle."
  * `PreToolUse` fires "Before a tool call executes. Can block it" via JSON
    `hookSpecificOutput.permissionDecision: "deny"` or exit code 2.
* **Settings files (`https://code.claude.com/docs/en/settings`)**:
  * Loaded from `~/.claude/settings.json` (user), `.claude/settings.json`
    (shared project), `.claude/settings.local.json` (project local),
    `--settings <file-or-json>` (session CLI flag, `claude --help`), and
    organization managed settings.

