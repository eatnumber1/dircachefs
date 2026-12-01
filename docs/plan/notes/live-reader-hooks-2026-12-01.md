# The live reader's hooks: a proposal for `.claude/settings.json` (2026-12-01)

Row F1299 (russ, 2026-12-01: "Shouldn't messaging be using the inbox
anyway?"). `tools/agents/tell.py NAME` reaches an interactive coordinator
through its inbox, which that live Claude Code session's hooks read
(`tools/agents/README.md`, "tell" and "The live reader"; the model
`formal/foreman_inbox_live.tla`). The hooks that run the reader are in
`live-reader-hooks-2026-12-01/hooks.json` beside this note, a file that no
harness reads. The branch carries them for review only.

**russ's decision** (2026-12-01, relayed by Main): russ chose "Yes,
coordinators only". Main: "the hooks go in, but the watcher exits at once in
any session that is not a named coordinator in the efforts table, so russ's
own sessions are untouched. Pin that exit in a test. The settings change goes
through review with the branch. After it lands, russ applies the
.claude/settings.json change, or I do on his word. Don't have a worker write
it."

## What the hooks do

Every Claude Code session of the repository would run them, with the main
checkout's `tell.py` (the command spelling of the guards' hooks):

| Event | Command | What it does for a named coordinator |
|---|---|---|
| SessionStart | `tell.py --hook watch` (`asyncRewake`, timeout 14 days) | waits for a message and wakes the idle session (exit 2) |
| UserPromptSubmit | `tell.py --hook prompt` (timeout 10 s), and `watch` | gives the queued messages as `additionalContext` |
| Stop | `tell.py --hook stop` (timeout 10 s), and `watch` | gives what came during the turn as a block whose reason is the batch |
| SessionEnd | `tell.py --hook end` (the default timeout, 1.5 s) | ends the watcher of the same CLI process |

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

Nothing depends on the hooks being applied. Before they are, no watcher runs,
and every send to an interactive coordinator exits 4 with "no reader of its
live session runs (it is closed, idle past its watcher, or its hooks are not
installed)": tell never reports a delivery that nobody will read. No test
reads the real settings for these hooks.

## The step to apply it, after F1299 lands

russ, or Main on his word, and nobody else:

1. In a lane on main's tip, on a new branch, merge the proposal's `hooks`
   into the settings. `.claude/settings.json` had only `PreToolUse` under
   `hooks` when this was written; check that it still has none of the four
   events, since jq's `+=` on objects replaces a key that both hold
   (`man jq`, jq 1.7, "Addition: +": "Objects are added by merging, that is,
   inserting all the key-value pairs from both objects into a single combined
   object. If both objects contain a value for the same key, the object on the
   right of the + wins"; "Arithmetic update-assignment": `a op= b` is
   "equivalent to a |= . op b"; `--slurpfile` "reads all the JSON texts in the
   named file and binds an array of the parsed JSON values to the given global
   variable"):

   ```sh
   jq --slurpfile p docs/plan/notes/live-reader-hooks-2026-12-01/hooks.json \
       '.hooks += $p[0].hooks' .claude/settings.json >| .review/settings.json
   mv .review/settings.json .claude/settings.json
   ```

2. Commit it as `F1299: .claude: run tell.py's live-reader hooks` and land it
   through `tools/agents:land`.
3. Restart each interactive coordinator session so that it loads the hooks,
   with `claude --resume ID`, without `--fork-session`, so that it keeps the
   `session` its state file names.

Until step 3, a send to that coordinator exits 4, as before.

**This step was never run**, not even as a dry run on a copy: no worker
reads, copies, merges or writes `.claude/settings.json` (Main, 2026-12-01),
so neither the `jq` command above nor its result has been checked. russ or
Main checks it when applying it: that the merged file is valid JSON, that it
keeps the `PreToolUse` hooks it had, and that its four new events hold
exactly the entries of `hooks.json`.
