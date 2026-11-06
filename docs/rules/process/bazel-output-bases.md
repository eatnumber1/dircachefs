---
id: rule-bazel-output-bases
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: bazel-output-bases
order: 10
layout: bullet
title: Bazel output bases are Main's to clean
index: process
index_order: 157
index_text: Main may clean, without asking, the Bazel output base of a checkout that will never be used again, once no build or run uses it, through Bazel; russ advised against cleaning a live lane's (russ, 2026-10-25).
---

**Main may clean, without asking, the Bazel output base of a checkout that
will never be used again** (russ, 2026-10-25: "From now on: you own the bazel
output directories, meaning you can clean them at your discretion.", and "You
probably should only clean the output base on lanes that are not being ever
used again."). Why: the root filesystem ran out of inodes that day, one lane's
output base holding 6.4 million of them, while Main waited to ask before
deleting. First check that no build or run uses the output base. Cleaning goes
through Bazel, since a Bash command may not name the cache ([no Bash on the
Bazel cache](/docs/rules/process/no-bash-bazel-cache.md)). A live lane's
output base is not cleaned, as russ advised: the next agent there pays a full
rebuild; inode pressure in a live lane goes to russ, since no command the
guard allows removes only the waste. This covers Bazel output bases only, not
other caches or working trees.
