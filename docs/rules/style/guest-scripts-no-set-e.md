---
id: rule-guest-scripts-no-set-e
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 4
order: 50
layout: bullet
title: Guest scripts do not use set -e
index: style
index_order: 1030
index_with: adl-hooks-hidden-friends
---

A guest script must not use `set -e`. When a check fails, the guest script
must print a `FAIL` line. A guest script must exit with `$FAILED`.

<!-- background -->

**Guest test scripts do not use `set -e`**: a failed check is a `TEST ...
FAIL` line and the script goes on. They set `FAILED=0`, source `lib.sh`,
`trap cleanup EXIT` (dumping the daemon log when something failed) and
`exit "$FAILED"`. The line protocol is in section 2.
