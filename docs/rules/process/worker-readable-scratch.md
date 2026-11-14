---
id: rule-worker-readable-scratch
kind: local
mechanized: none
audience: [author, orchestrator, style-review, correctness]
strength: rule
section: worker-readable-scratch
order: 10
layout: block
title: Worker-readable scratch
index: process
index_order: 155
index_text: A writing worker reads only its lane and the approved trees; downloads, logs and scratch belong under the lane's .review/, and foreman gives every worker a lane-local TMPDIR (russ, 2026-10-25, approved "OK" in F190).
---

**Worker-readable scratch** (russ, 2026-10-25, approved "OK" in
[F190](/docs/plan/followups/F190.tsv)): a writing worker reads only its lane and
the approved trees; every download, log or scratch file goes under
`LANE/.review/`. Foreman states this in every worker/fix prompt and starts
every worker backend, writing or read-only, with `TMPDIR=LANE/.review/tmp`,
created if missing; the review launchers, which are not workers, keep the
caller's environment. The checked-in `.gitignore` ignores `.review/`, which
is private to the lane.

The approved trees are `~/.cache/bazel`; the seven source trees
`~/Sources/linux`, `~/Sources/libfuse`, `~/Sources/mergerfs`,
`~/Sources/liburing`, `~/Sources/systemd`, `~/Sources/zfs` and
`~/Sources/qemu`; and the dashboard's data, `~/.cache/dcfs-dashboard` (russ,
2026-11-14, for Erlang's admission measurements, F941 and F949: "Yes Erlang
should be able to read ~/.cache/dcfs-dashboard."; that every writing worker
may read it is a reading, since foreman keeps one list, not russ's words). A
worker's edit tools may not write any approved tree; the lane sandbox still
binds the dashboard writable, for foreman's own writes there (premerge
stamps, the dispatch ledger). Foreman's `APPROVED_READ_TREES` supplies the
prompt preamble and OpenCode permissions. Foreman does not scan a brief's
prose for paths (russ, 2026-10-26: "The scan goes"): a brief may mention any
path and the run still starts.

`//tools/agents:foreman_test` covers the environment and prompt setup, and
`//tools:gitignore_test` checks that the checked-in `.gitignore` ignores
`.review/`. Neither can enforce where a worker writes after it starts, so
that part of the rule is not mechanized.

Workers repeatedly stopped on permission denials when documents, CI logs,
other briefs or their own logs lived outside the lane. A private scratch
directory keeps temporary downloads readable without a shared allowlisted
directory where lanes could see and clobber each other's files and leave
unowned files behind. The incident and ruling are recorded in F190.
