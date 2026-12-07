# The live reader's hooks in `.claude/settings.json` (2026-12-01)

**Status (2026-12-04): applied.** `.claude/settings.json` holds the hooks.
russ, 2026-12-04: "Yes go ahead and edit settings.json"; Main added them, and
`tell_test` holds the settings to `hooks.json`. An interactive session runs
them only once restarted (step 3 below).

2026-12-07: `hooks.json`'s commands fail open before Python starts (the
f1299i review of the branch: when the computed script path names no file,
`python3` itself exits 2, which blocks a prompt and a stop). Main applies
the same commands to `.claude/settings.json`, no worker writing a settings
file (Main, 2026-12-01), and `tell_test` holds the two equal, so its
settings equality test stays red until then.

Row F1299 is Main's instruction that `tools/agents/tell.py NAME` deliver to
every coordinator and choose the transport itself; it answers russ's question
of 2026-12-01, "Shouldn't messaging be using the inbox anyway?". `tell.py NAME`
reaches an interactive coordinator
through its inbox, which that live Claude Code session's hooks read
(`tools/agents/README.md`, "tell" and "The live reader"; the model
`formal/foreman_inbox_live.tla`). The hooks that run the reader are in
`live-reader-hooks-2026-12-01/hooks.json` beside this note, a file that no
harness reads; the settings hold a copy of its `hooks`.

**russ's decision** (2026-12-01, relayed by Main): russ chose "Yes,
coordinators only". Main: "the hooks go in, but the watcher exits at once in
any session that is not a named coordinator in the efforts table, so russ's
own sessions are untouched. Pin that exit in a test. The settings change goes
through review with the branch. After it lands, russ applies the
.claude/settings.json change, or I do on his word. Don't have a worker write
it."

## What the hooks do

Every Claude Code session of the repository runs them, with the main
checkout's `tell.py` (the command spelling of the guards' hooks):

| Event | Command | What it does for a named coordinator |
|---|---|---|
| SessionStart | `tell.py --hook watch` (`asyncRewake`, timeout 14 days) | waits for a message and wakes the idle session (exit 2) |
| UserPromptSubmit | `tell.py --hook prompt` (timeout 10 s), and `watch` | gives the queued messages as `additionalContext` |
| Stop | `tell.py --hook stop` (timeout 10 s), and `watch` | gives what came during the turn as a block whose reason is the batch |
| SessionEnd | `tell.py --hook end` (the default timeout, 1.5 s) | ends the watcher of the same CLI process |

Every command fails open before Python starts: it computes the script
path, `t="${CLAUDE_PROJECT_DIR%%/lanes/*}"/tools/agents/tell.py`, and
leaves with exit 0 when no file is there, `CLAUDE_PROJECT_DIR` unset or a
tree that has no `tools/agents/tell.py` (a checkout that is mid-checkout
or predates the hooks, a clone under another path holding `/lanes/`), so
`python3` never answers with its own "can't open file" exit 2, which per
the hooks reference would block a UserPromptSubmit prompt and a Stop (the
f1299i review of the branch). The prompt, stop and end commands also turn
any non-zero exit of `python3` into 0; `watch` keeps its exit, the wake
(`tools/agents/tell_test.py:test_the_tell_commands_fail_open_before_python_starts`).

In every other session each command ends at once, having made no file and
printed nothing: the session is named by the hook input's `session_id`
(https://code.claude.com/docs/en/hooks, "Common input fields": "Current
session identifier"), and it is a coordinator only when the session file of a
coordinator of `docs/plan/efforts/README.md`, marked `"mode": "interactive"`,
names it as its `session`. No `session_id`, an empty one, input that is not
JSON and a table that cannot be read all fail closed. `tell_test` pins this
for each of the four entry points.

The watcher never outlives its session: it ends when its CLI exits (a pidfd),
when its session ends while the CLI lives on (`/clear`, `/resume`: the `end`
hook), when it wakes the session, and last a minute before its hook timeout,
which the CLI enforces on an `asyncRewake` hook (hooks reference, "Run hooks
in the background"). The hooks reference says nothing of killing a background
hook when an interactive session ends, so the watcher does not rely on it.
The CLI's kill at that timeout cannot signal the watcher, so its own deadline
is the one timer it has (`docs/rules/style/no-timers.md`; `WATCH_SECONDS` in
`tell.py` says so).

Nothing depends on a session having loaded the hooks. In one that has not, no
watcher runs, and every send to it, if it is an interactive coordinator, exits
4 with "no reader of its live session runs (it is closed, idle past its
watcher, or not restarted since the live reader's hooks were added to
.claude/settings.json)" and the interim route: a message that cannot
wait goes by `SendMessage` to that live session, as before F1299 (Main,
2026-12-01, row F1299: "the SendMessage fallback on exit 4 until the
hooks are applied is fine"; `docs/rules/process/escalate-to-main.md`).
tell names a reader only while one is there when it looks (the model's
`ReportTrue`; `tell_test`); what happens after it looked is in
`tools/agents/README.md`, "tell". `tell_test` holds the real settings'
hooks to `hooks.json` and the `PreToolUse` guards, entry for entry.

## The steps after F1299 lands

1. Done, 2026-12-04: Main merged the `hooks` of `hooks.json` into
   `.claude/settings.json` on russ's word; `PreToolUse` is unchanged.
2. Done, 2026-12-04 on the branch: commit `fa453b3a9` holds the settings
   change, `F1299: .claude: the settings hold the live reader's hooks`.
3. Restart each interactive coordinator session so that it loads the hooks,
   with `claude --resume ID`, without `--fork-session`, so that it keeps the
   `session` its state file names.
4. Once step 3 is done for every interactive coordinator, end the
   `SendMessage` fallback: take it out of
   `docs/rules/process/escalate-to-main.md`, its index line and the exit-4
   text of `tools/agents/tell.py` (and its test), and give the step's date
   here. Until then a send to a coordinator not yet
   restarted exits 4, as before, and the fallback holds.
