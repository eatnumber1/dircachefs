---
id: rule-ownership
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 220
layout: bullet
title: Ownership
index: style
index_order: 240
index_with: std-optional-string-view
index_label: ownership: a descriptor is a `FileDescriptor`; a raw `int` only at the libc doors (russ, 2026-10-20)
---

**Ownership**: an owned descriptor is a `FileDescriptor` (`dcfs/fd.h`),
passed by value to hand it over; a borrowed one is a `const FileDescriptor &`
parameter, and an optional borrowed one an
`absl::optional_ref<const FileDescriptor>` (russ, 2026-10-20: "dcfs/backing.cc
uses ints for FDs. Use FileDescriptor."). A call that returns a new
descriptor returns a `FileDescriptor`. The raw `int` may appear only where
a libc-shaped call takes it (the `syscalls::` and `backing::` doors, `*fd`
at the call); the `int` borrows still in the tree (`SyncfsMadeDurable`,
`MountFds`, `device_id.h`, `file_handle.h`, `mounts_below.h`,
`instance_lock.h`, `subprocess.h`, `startup_channel.cc`,
`umount_helper.cc`) are plan step 25.80's remaining work. Scope-exit work is
`absl::Cleanup` (6 uses). In `dcfs/` only
`syscalls.cc` calls `close()` by hand.
