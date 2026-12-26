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

dcfs must not have a setting without the approval of russ. dcfs must choose a
value from an observed fact instead of a setting.

<!-- background -->

**dcfs is as knobless as possible: a setting exists only with russ's approval,
and otherwise dcfs decides from what it can observe.** russ, 2026-11-14 (US
Pacific): "I want all settings to come to me to approve. I want dcfs to be as
"knbless" as possible. In nearly all cases we can decide better than the user
can."

(A reading, 2026-11-17, not russ's words:)
- A setting is one that a shipped dcfs binary (built from a target under `dcfs/`
  that is not `testonly`, with the libraries its Bazel target depends on, Abseil
  and libfuse among them; the C library and the toolchain's runtime are not
  among them) defines or reads: a flag, a mount option dcfs acts on itself
  (one with the `dcfs.` prefix, or one of mount(8)'s generic flags the helper
  applies: `nosuid`, `nodev`, `noexec`, their opposites and `ro`; libfuse's
  options are no longer passed through), an environment variable or a file,
  that a user or an administrator can set or change to alter what dcfs does.
  Any other mount option without the `dcfs.` prefix is not a setting: dcfs
  makes no backing mount, so `mount.dcfs` refuses such an option, or ignores
  it (mount(8)'s own, such as `nofail` and `x-*`, and any on a remount);
  `remount` itself is mount(8)'s request, not a setting. Nor is state dcfs
  observes in the kernel or the
  backing, such as the backing mount's atime flags it reads with statvfs, nor a
  knob of the tests, the harness, `bench/` or `tools/`. Before you add a setting
  or change what one does, ask russ, with what it decides and why dcfs cannot
  decide it from the backing, the kernel or its own state.
- Abseil's flags are approved as groups (russ, 2026-11-14: "All the debugging
  and logging flags can stay, and anything else from Abseil."). russ's answer
  for each of today's settings is its row in tools/approved_settings.txt; a
  row marked "unreviewed, seeded 2026-12-10" still awaits his ruling.
- tools/approved_settings.txt lists the approved settings, and the
  approved_settings check of tools/repo_shape.py (run by
  //tools:shipped_sources_test) fails on a row whose setting is no longer
  read, and on a setting it does not list: an ABSL_FLAG or
  a `FLAGS_` global, a getenv or environ, a `dcfs.` mount option, one of
  mount(8)'s generic flags the helper reads (a row `option nosuid`; russ,
  2026-12-21: "the mount helper may apply mount's generic flags to make our
  mount stricter, yes.") or a helper's command-line argument in the sources of
  the shipped binaries and of everything they depend on. It does not see a
  file dcfs reads, the C library linked into
  `main` (glibc reads GLIBC_TUNABLES, the MALLOC_ variables, TZ and
  others itself; its sources are not among those scanned) or a setting read
  any other way; the correctness review (`dcfs-reviewer`) does.
- Whole classes are permitted (russ, 2026-12-22: "Blanket exception for glibc
  knobs. Those are permitted to stay." and "LLVM's C++ runtime is also a
  permitted set of knobs."): the rows `class glibc` and `class llvm_runtime` of
  tools/approved_settings.txt. Passing the environment on to a child dcfs execs
  is no setting of dcfs (russ, 2026-12-22: "pass-through is permitted. Turning
  a different program's knob that's not part of dcfs is not a dcfs knob, even
  if the setting passes through dcfs"). The link-level ban on getenv and
  environ (tools/banned_symbols.txt) enforces the rest: an object that reads
  the environment needs an approved row. An object that only copies the
  environment to hand it to a child's exec has an `environ` allow line in
  that file with the reason "pass-through to a child's exec (russ,
  2026-12-22)", and the approved_settings scan excuses the one word `environ`
  in its source (not `__environ`, a getenv, /proc/PID/environ or main's
  envp, and no second use); nothing else is excused.
