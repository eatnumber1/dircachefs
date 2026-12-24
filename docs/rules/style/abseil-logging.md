---
id: rule-abseil-logging
kind: local
mechanized: repo_shape:debug_logging
audience: [author, style-review]
strength: rule
section: 1.7
order: 10
layout: block
title: Abseil logging, nothing on top
index: style
index_order: 970
index_with: adl-hooks-hidden-friends
---

Abseil logging, `absl/log/log.h` and `check.h`, with Abseil's own flags and
nothing on top: no wrapper macros, no `DLOG`/`DCHECK`, no `--log_dir`.

<!-- background -->

Abseil logging, `absl/log/log.h` and `absl/log/check.h`, with Abseil's own
semantics and flags and nothing on top: no wrapper macros, no `DLOG` (the
shipped binary is the tested one), no `--log_dir`. `main.cc` sets the
default stderr threshold to WARNING before flag parsing (russ: errors and
warnings are visible by default); `--stderrthreshold=0` adds INFO,
`--minloglevel` drops levels everywhere, `--v` and `--vmodule` turn on the
verbose levels below. Rate-limit a site with `LOG_EVERY_N`,
`LOG_EVERY_N_SEC` or `LOG_FIRST_N` where it can fire per request; there is
no blanket rule. A daemonised dcfs's stderr is `/dev/null`: it logs to
syslog, at or above the same `stderrthreshold` (docs/design.md,
"Daemonization").
