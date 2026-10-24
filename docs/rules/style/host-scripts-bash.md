---
id: rule-host-scripts-bash
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 4
order: 30
layout: bullet
title: Host-side scripts are bash
index: style
index_order: 610
index_with: cpp-over-shell
---

**Host-side scripts are bash**: `#!/bin/bash`, then `set -euo pipefail`
(our narrowing; the guide only says to use `set` flags sparingly). 8 do
today (`.github/ci/*`, `formal/trace_validate.sh`,
`third_party/alpine/tools_test.sh`, `third_party/alpine/busybox_test.sh`).
Lines are wrapped at 80 columns.
