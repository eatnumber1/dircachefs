---
id: rule-guest-scripts-busybox-sh
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 4
order: 40
layout: bullet
title: Guest scripts are busybox sh
index: style
index_order: 620
index_with: cpp-over-shell
---

A guest script must use POSIX shell. A line of a guest script must not exceed
80 columns.

<!-- background -->

**One documented deviation: scripts that run inside the busybox guest**
(`test/qemu/guest/*`, `guest/init`) are POSIX `sh` (`#!/bin/sh`: no
`[[`, arrays, `local` or `function`; `[ ]`, `$(...)`), because the guest
has no bash. They still follow the guide's layout, naming and quoting, and
wrap lines at 80 columns. Revisit when the Debian guest can put bash in
every guest.
