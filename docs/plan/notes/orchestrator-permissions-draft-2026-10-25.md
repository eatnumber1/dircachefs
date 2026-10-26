# Orchestrator permission profiles: shelved draft (2026-10-25)

Status: shelved. russ, 2026-10-25: "nevermind on the hard block. Stash it
somewhere, we can come back to it if you keep drifting". Follow-up row: F197
(held). Nothing here is applied.

Main's recommendations on the three open questions (section 6):

1. Deny all repository writes except `docs/plan/notes/handoff-*.md`.
2. Deny `git merge`.
3. The bash_guard hook's denied list comes from the same source list as the
   two profiles.

The draft follows, as written by foreman-1 on 2026-10-25.

## Draft

Author: foreman-1 (sub-orchestrator-1). For Main and russ.
Sources read: Claude Code "Configure permissions" and settings pages
(https://code.claude.com/docs/en/permissions, /settings); OpenCode
"Permissions" and "Config" pages (https://opencode.ai/docs/permissions,
/config); repo `.opencode/opencode.jsonc`, `OPENCODE.md`,
`.claude/settings.json`, `tools/agents/foreman.py` `opencode_config()`.

## Goal

An orchestrator session coordinates: it reads, messages, launches foremen,
runs the gate and `merge_lane.py`, and writes only its own notes. It must not
edit source, commit by hand, run bare `bazel`, or kill processes it did not
start.

## 1. Claude Code profile

Where: a file outside the repo, e.g. `~/.config/dcfs/orchestrator.claude.json`,
loaded for one session only:
`claude --settings ~/.config/dcfs/orchestrator.claude.json`.
`--settings` merges over user/project settings for that session, so nothing
else changes. Rule order is deny > ask > allow (permissions page), so the
denies below win over any broader allow in the other settings files.

```json
{
  "permissions": {
    "deny": [
      "Edit",
      "Write",
      "NotebookEdit",
      "Bash(git commit *)",
      "Bash(git rebase *)",
      "Bash(git checkout *)",
      "Bash(git reset *)",
      "Bash(git push *)",
      "Bash(bazel *)",
      "Bash(bazelisk *)",
      "Bash(kill *)",
      "Bash(pkill *)",
      "Bash(docker *)"
    ],
    "ask": [
      "Bash(git merge *)",
      "Bash(rm *)"
    ],
    "allow": [
      "Read",
      "Grep",
      "Glob",
      "SendMessage",
      "ListAgents",
      "Edit(~/.cache/dcfs/**)",
      "Write(~/.cache/dcfs/**)",
      "Edit(~/.claude/projects/**/memory/**)",
      "Write(~/.claude/projects/**/memory/**)",
      "Bash(git status *)",
      "Bash(git log *)",
      "Bash(git diff *)",
      "Bash(git show *)",
      "Bash(git fetch *)",
      "Bash(python3 -I tools/agents/bazel_gate.py *)",
      "Bash(python3 -I tools/agents/merge_lane.py *)",
      "Bash(python3 -I tools/agents/foreman.py *)"
    ]
  }
}
```

Note: the deny on bare `Edit`/`Write` also covers the allow carve-outs, because
deny beats allow. To keep the notes carve-out, drop `Edit`/`Write` from deny
and instead deny path-scoped: `Edit(/home/russ/Sources/**)`,
`Write(/home/russ/Sources/**)`. Recommended; the JSON above is the strict
variant. Likewise `Bash(bazel *)` denies the direct call only, and the gate is
allowed because its command line starts with `python3`.

## 2. OpenCode profile

Where: for one `opencode run`, `OPENCODE_CONFIG_CONTENT='<json>'` (as
`foreman.py` does) or
`OPENCODE_CONFIG=~/.config/dcfs/orchestrator.opencode.json`.
OpenCode is last-match-wins within a permission map, so catch-alls come first.

```json
{
  "permission": {
    "read": "allow",
    "grep": "allow",
    "glob": "allow",
    "list": "allow",
    "edit": {
      "*": "deny",
      "~/.cache/dcfs/**": "allow"
    },
    "bash": {
      "*": "ask",
      "git status*": "allow",
      "git log*": "allow",
      "git diff*": "allow",
      "git show*": "allow",
      "git fetch*": "allow",
      "python3 -I tools/agents/bazel_gate.py*": "allow",
      "python3 -I tools/agents/merge_lane.py*": "allow",
      "python3 -I tools/agents/foreman.py*": "allow",
      "git commit*": "deny",
      "git rebase*": "deny",
      "git checkout*": "deny",
      "git reset*": "deny",
      "git push*": "deny",
      "bazel*": "deny",
      "kill*": "deny",
      "pkill*": "deny",
      "docker*": "deny"
    },
    "external_directory": {
      "*": "deny",
      "~/.cache/dcfs/**": "allow"
    }
  }
}
```

`edit` covers write and patch in OpenCode. No messaging tool exists in
OpenCode, so the "SendMessage" line has no counterpart.

## 3. Per rule: can each tool express it?

| Rule | Claude Code | OpenCode |
|---|---|---|
| No source edits | yes (`Edit`/`Write` deny, path-scoped) | yes (`edit` map) |
| Notes dir writable | yes (path allow; needs path-scoped deny, see note) | yes (last match) |
| No hand commit/rebase/checkout/push | prefix match only | prefix match only |
| No bare bazel | prefix match only | prefix match only |
| Gate / merge_lane / foreman allowed | yes by command prefix | yes by command prefix |
| No kill of others' processes | prefix match only; cannot tell own PID from another's | same |
| Docker untouched | prefix match only | same |
| Reads limited to lane | partly (`Read` deny paths) | yes (`external_directory`) |

## 4. What neither can block

Bash rules are not a security boundary. Both tools match the command string:

- `/usr/bin/git commit`, `command git commit`, `env git commit`,
  `sh -c "git commit"`,
  `bash -c`, `git -C dir commit` (the Claude Code docs warn that argument and
  wrapper variants can evade prefix patterns).
- A permitted script (`merge_lane.py`, `foreman.py`) writes files and commits
  by design, so a session allowed to run it can change the tree indirectly.
- Python/Perl one-liners writing files; redirection `>` in an allowed command.
- Shell-level `kill` via `xargs`, `pgrep ... | ...`.

To close these: keep the existing `bash_guard` PreToolUse hook (a blocking hook
runs before allow rules; per the permissions page it exits 2 to refuse) and add
the same denied-prefix list there, matching after normalising wrappers; or run
the session in a sandbox/user without write access to the source tree.

## 5. One list, checked

Proposal (follow-up row, not done here): one checked-in list
`tools/agents/orchestrator_permissions.json` (rule id, tool-neutral
pattern, action). A generator emits both profiles; a test
(like the foreman approved-trees parity test with `.opencode/opencode.jsonc`)
fails if a committed profile differs from the generated one, and if the
bash_guard denied list lacks a pattern from the list. Per-rule "expressible"
column above becomes a field so unexpressible rules are listed, not silent.

## 6. Open questions for russ

1. Strict (all `Edit`/`Write` denied) or path-scoped deny of `~/Sources/**`?
   I recommend path-scoped, so the handoff file stays writable.
2. Should `git merge` be `ask` or denied? merge_lane.py is fast-forward only,
   so I would deny it.
3. Will the hook list move to the same source list?
