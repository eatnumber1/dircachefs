---
id: rule-no-uapi-copies
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.1
order: 70
layout: bullet
title: No copies of UAPI definitions
index: style
index_order: 80
index_with: include-what-you-use
---

**No copies of UAPI definitions.** The pinned sysroot's kernel headers
(`<linux/fs.h>` and the rest of trixie's linux-libc-dev, step 7.1b) are
the only source of a kernel constant, struct or ioctl number: no
`#ifndef FS_IOC_...` shim, no local `struct` mirroring a UAPI one. A
definition that is missing means the pin is too old: raise the pin, do
not paste the definition (step 7.1d removed `dcfs/fsuuid_compat.h` and the
`FS_CASEFOLD_FL` shim of `casefold_helper.c`). One shim remains: the
`FS_IOC_SHUTDOWN` definition in `tools/testutil.c`, because the pinned
sysroot's `<linux/fs.h>` (6.12) predates it; it goes when the pin is
raised.

A second exception is a value the kernel keeps to itself (Main's ruling,
2026-11-18): a kernel-internal value that no package's headers ship, so that
no pin can supply it, such as the `FILEID_*` handle types of the kernel's
exportfs header and btrfs's `BTRFS_FID` sizes, may be defined once, cited
where it is defined by kernel version and `path:symbol`, and checked by a
guest test against the running kernel (`name_to_handle_at(2)` returns that
type and size). A value a UAPI header ships is never such a value.
