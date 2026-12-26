---
id: rule-kill-only-your-own
kind: local
mechanized: //tools/agents:bash_guard_test
audience: [author, orchestrator]
strength: rule
purpose: An agent killed another agent's test run without checking whose it was (Main, 2026-11-10).
who: [everyone]
applies_when: You are about to stop or signal a process.
section: kill-only-your-own
order: 10
layout: block
title: Kill only your own processes
index: process
index_order: 159
index_text: Signal only a process your own agent started (the nearest agent CLI above the hook, or its descendants), a run your coordinator session launched (its `DCFS_DISPATCHER_STATE`, in any lane) or one whose working directory is under your own lane; `tools/agents/bash_guard.py` refuses a `kill`, `pkill` or `killall` of anyone else's and names the owner's lane (Main's ruling in F838, 2026-11-10).
---

An agent must not signal a foreign process. An agent may signal an orphan
process. An agent must signal a process by the PID of the process.

<!-- background -->

A foreign process is one that is not the caller's, as below.

**Kill only your own processes** (Main's ruling of 2026-11-10 in
[F838](/docs/plan/followups/F838.tsv): an agent killed another agent's
`//tools/...` test run, PID 1381487, without checking whose it was, and the
before-stop checklist was the only guard): a Bash or Monitor command that
signals a process that is not the caller's is refused. A process is the
caller's when its working directory is under the caller's lane (or that
lane's `.gate` tree; for a session in the main checkout, under it but not
under one of its lanes), or when it is the agent CLI that runs the hook
(the nearest Claude Code, OpenCode or agy above it; Main's ruling of
2026-11-10) or a descendant of it, or in a session that agent leads. For
these two cases, no other agent CLI may sit between the process and the
caller (a process's owner is the nearest Claude Code, OpenCode or agy above
it). The top
of a session does not count: it is russ's login or tmux shell, shared by Main,
every interactive session and every worker started under it, so a
process a worker started belongs to that worker, not to Main. A hook run by hand, with no agent CLI above it, has nothing to anchor
on, and the guard says so in its context. It anchors on the hook's parent,
and what that started, when the parent leads no session. When the parent
leads a session (the top of a session, which does not count, as above;
F852) or is gone, it anchors on nothing, and then only a process in your
own lane or an orphan is yours. A process whose
directory is outside every lane (a Bazel test runs in the output base)
belongs to the lane of the nearest ancestor that has one (its Bazel server).
The refusal names the process and the lane that owns it.

A coordinator's runs are also its own, in every lane (russ, 2026-11-19: "I ran
the kill, but I want to stop doing that. How can we make it so you can safely
do it until the fix actually gets in?";
[F1108](/docs/plan/followups/F1108.tsv)): a coordinator session puts its state
file in `DCFS_DISPATCHER_STATE` of everything it starts, so a process whose
`/proc/PID/environ` names the same state file as the hook's own environment
was started by the caller's session, however deep in the run's tree, in
whatever lane, detached by `setsid` or not, and the guard reads no working
directory of it or of an ancestor. A process with no such entry, or an
unreadable environment, is judged as before. Gap (Main,
2026-11-19): a worker inside a coordinator's run inherits that state file, so
its hook may stop the coordinator's other runs too; a follow-up row narrows it
to the run's own descendants.

What is checked: `kill [-SIG] PID...` (plain numbers; a variable, a command
substitution, `0` or a process group cannot be checked and is refused, and so is
any word that starts with `-` after the first PID, where bash reads `-1` as a
process group), `pkill` and `killall` (the processes their pattern matches, as
`pkill` matches: the command name, or with `-f` the whole command line; every
name of a `killall`, a name cut to 15 characters, `-r` as a search; a selector
other than a name, such as `-u`, `-P`, `-t`, `-s`, `-g` or `-F`, a `killall`
name with a slash and a pattern with `\<`, `\>`, a bracket class or a backslash
inside a bracket cannot be checked and is refused; a `killall` name without `-r`
is compared whole, as text, so `c++` is a name), inside a pipeline, an `&&`
chain, a loop or `if` body, a brace group or function body, or the script of
`sh -c` and `eval`, and behind `sudo`, `env`, `nohup`, `time`, `timeout`,
`nice`, `ionice`, `setsid`, `builtin`, `busybox`, `stdbuf`, `chrt`, `taskset`
and `flock`, whatever those run (a kill, `sh -c`, `xargs`). A kill fed by
`xargs` or `parallel` takes its PIDs from standard input and is refused.
Patterns are Python regular expressions, not POSIX extended ones, so an unusual
pattern may match differently from `pkill`'s. Gaps: a launcher this list does
not name (`ssh host kill N`, a script that kills), a here-document, a backtick
or `$(...)` command, `coproc kill N` and a kill in an option value the guard
takes for text are not seen; nor is a kill behind an option cluster that takes a
value (`sudo -iu root kill 4242`) or behind a variable (`$k 4242`). A Bazel
server started by hand in a lane where no agent lives counts as an orphan, and a
Bazel test run from the main checkout is never Main's by directory (the guard
refuses it). An orphan may be killed by anyone (Main's ruling of 2026-11-10 in
F838: otherwise a run whose owner is gone, as in the 2026-10-07 class of about
90 orphaned loops, could be stopped only by russ). A process is an orphan when
it is the caller's user's, its working directory is in a lane, its session
leader is dead or it was reparented to init or a subreaper (`systemd`), and no
agent (a Claude Code, OpenCode or agy CLI) is alive as that process, as one of
its ancestors, in its session, or anywhere with that lane as its directory.
The last condition matters: every Bash shell is its own session (measured on
2026-11-10 in a Bash tool shell, not in the hook's own process: the shell's
session is its own PID and its parent is Claude Code), so a backgrounded
`bazel test &` or poll loop outlives the shell and is reparented while its agent
is alive; reparenting alone is no proof the owner is gone, and such a run stays
unkillable by anyone else. The permission says which case applied, as context to
the agent: the PID, the command, the lane, and the case.

Not refused: `kill -l`, `kill -0` (unless a later `-s` or `-n` changes the
signal), `kill %1` (the shell's own jobs), `pgrep`,
text that mentions kill (`echo kill 123`), and a PID that no longer exists.

Fails closed (the F798 ruling): a `/proc` entry that exists but cannot be read
(another user's `cwd`, a garbled `stat`) is refused, because nothing proves it
is the caller's.

Why: lanes run in parallel and a PID is only a number. Two agents on one
machine share a PID space, and a `kill` that was right for the caller's own
run is wrong for a neighbour's.

`tools/agents/bash_guard.py` enforces it and `//tools/agents:bash_guard_test`
covers it. The guard is the Claude Code `PreToolUse` hook on Bash and Monitor;
the OpenCode and agy adapters are F350's, and agy's gap is F621, so the gap
for the rule is recorded there and not here.
