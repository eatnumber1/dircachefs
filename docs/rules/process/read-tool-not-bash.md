---
id: rule-read-tool-not-bash
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: read-tool-not-bash
order: 10
layout: bullet
title: Read tool not Bash for reading files
index: process
index_order: 531
index_text: Read files with the Read tool, not cat, sed or head in Bash, since sessions with no approval surface refuse Bash reads (Main, 2026-12-01, row F1313).
---

**Read files with the Read tool, not cat, sed or head in Bash** (Main,
2026-12-01, row F1313: "Read files with the Read tool, not cat, sed or head
in Bash; sessions with no approval surface refuse Bash reads."). In
Church's reading (2026-12-01, not Main's words): a session with no one to
approve its calls is refused a Bash call that reads a file even when the
file is one it may read, and a refusal stops it ([stop on
denial](/docs/rules/process/stop-on-denial.md)).

Why (Main's account, row F1313): in the week before 2026-12-01, three
coordinators (Hopper, Floyd and Milner) were refused Bash reads or copies
of files they were allowed to read, and stopped.
