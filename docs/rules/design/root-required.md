---
id: rule-root-required
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
purpose: russ, 2026-12-10: "dcfs requires a fully privileged root to run"; it opens files by handle, mounts, and takes on callers' credentials.
who: [everyone]
applies_when: You touch how dcfs starts, or a call that needs a privilege.
section: root-required
order: 10
layout: bullet
title: Root required
index: code
index_order: 50
index_text: Root is required; there are no unprivileged fallbacks.
---

When dcfs lacks a privilege, dcfs must refuse to start. dcfs must not contain
a fallback for a missing privilege.

<!-- background -->

**Root.** dcfs needs `CAP_DAC_READ_SEARCH` for `open_by_handle_at`,
`CAP_SYS_ADMIN` to mount and to register passthrough backing files, and
`CAP_SETUID`/`CAP_SETGID` to take on callers' filesystem credentials.
There are no fallback paths for running without them (for example, no
name-based walk when `open_by_handle_at` fails with `EPERM`): `mount.dcfs`
refuses to start unless it runs as uid 0 (`RequireRoot`) in the init user
namespace (`RequireInitUserNamespace`, `dcfs/main.cc`), since a child
namespace's root lacks the capabilities where the kernel checks them, and
holds every capability in its effective and permitted sets
(`RequireFullPrivileges`, `dcfs/backing.h`; russ, 2026-12-10, on a daemon
without `CAP_SYS_PTRACE`: "Yes, refuse to start. dcfs requires a fully
privileged root to run").
