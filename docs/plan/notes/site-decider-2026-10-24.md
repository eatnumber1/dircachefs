# Deciding magic-number sites: per file against per site (2026-10-24)

Step 25.97c asks to measure, on three files, the deciding model's tokens and
findings per site against per file, and to batch the burn-down by what wins.

Method: Claude Sonnet 5.5, effort medium, through foreman
`--single --read-only` (plan mode, no edits), from a checkout of main at
3b858930. The
sites came from `tools/agents/site_edit.py sites`. A per-file run got every
site of one file; a per-site run got one site of `dcfs/instance_lock.cc`. The
prompts are `~/.cache/dcfs/foreman-prompts/so2-25.97c-file-*.md` and
`so2-25.97c-site-*.md`; the outputs, with `tokens.json`, are under
`~/.cache/dcfs/foreman-runs/25.97c-*`. Cost is the CLI's list-price estimate
(`cost_usd`), not what the subscription is charged.

| run | sites | cost (USD) | per site | seconds |
|---|---|---|---|---|
| per file, `dcfs/instance_lock.cc` | 5 | 0.134 | 0.027 | 53 |
| per file, `dcfs/mount_dcfs.cc` | 7 | 0.175 | 0.025 | 66 |
| per file, `dcfs/escape.cc` | 9 | 0.117 | 0.013 | 37 |
| per site, `instance_lock.cc` 82:25 | 1 | 0.114 | 0.114 | 43 |
| per site, 111:26 | 1 | 0.102 | 0.102 | |
| per site, 112:16 | 1 | 0.109 | 0.109 | 37 |
| per site, 112:54 | 1 | 0.107 | 0.107 | 40 |

The fifth per-site run (111:62) had not finished when this was written; a
first attempt of 111:26 was refused by the quota meter and rerun.

Findings: the per-file run named all five `instance_lock.cc` sites, each with
a kernel citation at the pinned tag (`fs/locks.c` `lock_get_status`,
`fs/proc_namespace.c:143`), and saw that lines 111 and 112 index one record
layout. The per-site runs disagreed with each other on that layout: 111:26 and
112:16 answered "no constant" while 112:54 named its sibling field, and 82:25
chose an index constant where the per-file run chose a count.

Decision: the burn-down runs per file. It is about four times cheaper per site
and its decisions are consistent within a file, which per-site runs are not.
