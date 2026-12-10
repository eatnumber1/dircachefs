---
id: rule-knobless
kind: local
mechanized: none
audience: [author, correctness, orchestrator]
strength: rule
section: general-design
order: 30
layout: block
title: dcfs is as knobless as possible
index: code
index_order: 307
index_text: A setting exists only with russ's approval; otherwise dcfs decides from what it can observe (russ, 2026-11-14: "I want all settings to come to me to approve. I want dcfs to be as "knbless" as possible. In nearly all cases we can decide better than the user can.").
---

**dcfs is as knobless as possible: a setting exists only with russ's approval,
and otherwise dcfs decides from what it can observe.** russ, 2026-11-14 (US
Pacific): "I want all settings to come to me to approve. I want dcfs to be as
"knbless" as possible. In nearly all cases we can decide better than the user
can."

(Church's reading of Brooks's message 587, 2026-11-17, with the rules seat's
messages from 640 on, not russ's words:)
- A setting is one that a shipped dcfs binary (built from a target under `dcfs/`
  that is not `testonly`, with the libraries its Bazel target depends on, Abseil
  and libfuse among them; the C library and the toolchain's runtime are not
  among them) defines or reads: a flag, a mount option dcfs or libfuse acts on
  itself (one with the `dcfs.` prefix, or a libfuse option passed with
  `dcfs.fuse_opt`), an environment variable or a file, that a user or an
  administrator can set or change to alter what dcfs does. A mount option
  without the `dcfs.` prefix is not a setting: dcfs makes no backing mount, so
  `mount.dcfs` refuses such an option, or ignores it (mount(8)'s own, such as
  `nofail` and `x-*`, and any on a remount); `remount` itself is mount(8)'s
  request, not a setting. Nor is state dcfs observes in the kernel or the
  backing, such as the backing mount's atime flags it reads with statvfs, nor a
  knob of the tests, the harness, `bench/` or `tools/`. Before you add a setting
  or change what one does, ask russ, with what it decides and why dcfs cannot
  decide it from the backing, the kernel or its own state.
- Abseil's flags are approved as groups (russ, 2026-11-14: "All the debugging
  and logging flags can stay, and anything else from Abseil."). Which settings
  count, and russ's answer for each of today's, are recorded in plan step 26.48
  and its source, `docs/plan/notes/settings-inventory-2026-11-14.md`, neither
  landed yet.
- tools/approved_settings.txt lists the approved settings, and the
  approved_settings check of tools/repo_shape.py (run by
  //tools:repo_shape_test) fails on a setting it does not list: an ABSL_FLAG or
  a `FLAGS_` global, a getenv or environ, a `dcfs.` mount option or a helper's
  command-line argument in the sources of the shipped binaries and of
  everything they depend on. It does not see a file dcfs reads, a libfuse
  option passed through `dcfs.fuse_opt`, the C library linked into
  `main_static` (glibc reads GLIBC_TUNABLES, the MALLOC_ variables, TZ and
  others itself; its sources are not among those scanned) or a setting read
  any other way; the correctness review (`dcfs-reviewer`) does.
