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

A host script must use bash. A line of a host script must not exceed 80
columns. A host script must start with `set -euo pipefail`.

<!-- background -->

**Host-side scripts are bash**: `#!/bin/bash`, then `set -euo pipefail`
(our narrowing; the guide only says to use `set` flags sparingly). 7 do
today (`.github/ci/*`).
Lines are wrapped at 80 columns.
