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

**No copies of UAPI definitions.** The pinned sysroot's headers
(`<linux/fs.h>` and the rest of trixie's linux-libc-dev, step 7.1b, and the
headers of the -dev packages pinned into the sysroot) are the only source of a
kernel constant, struct or ioctl number: no `#ifndef FS_IOC_...` shim, no
local `struct` mirroring a UAPI one. A definition that is missing means the
pin is too old or the package that ships it is not pinned: raise the pin, or
pin the package, and do not paste the definition (step 7.1d removed
`dcfs/fsuuid_compat.h` and the `FS_CASEFOLD_FL` shim of `casefold_helper.c`).
One shim remains: the `FS_IOC_SHUTDOWN` definition in `tools/testutil.c`,
because the pinned sysroot's `<linux/fs.h>` (6.12) predates it; it goes when
the pin is raised.

Another exception, a lasting one, is a value the kernel keeps to itself
(Main's ruling, 2026-11-18, row F1092, under [principle settles
question](/docs/rules/process/principle-settles-question.md) and russ's
[kernel headers match the tested
kernel](/docs/rules/style/kernel-headers-match-test-kernel.md): the remedies
above, raise the pin or pin a package, cannot supply a value no pin ships). It
is a value or a struct layout the kernel defines only outside its UAPI (in no
header under `include/uapi/` of the tested kernel or a later one) and that no
userspace library's -dev package of Debian trixie, the sysroot's suite, ships:
a search of trixie's Contents index for the file name of the kernel header
that defines it finds that file only in kernel build trees such as
`linux-headers-*`, which do not count. Such are the `FILEID_*` handle types of
the kernel's exportfs header, btrfs's `BTRFS_FID` sizes and the layout of its
packed `struct btrfs_fid`. A value a trixie -dev package ships is no such
value: `xfs_fs.h` is found in xfslibs-dev, so step 14.2 pins xfslibs-dev into
the sysroot and includes `<xfs/xfs_fs.h>`. Such a value or layout may be
defined once (a repo_shape check that one header alone defines these names is
row F1095; until it lands, review applies it), cited where it is defined by
kernel version and `path:symbol`, and checked by a guest test against the
running kernel at test time. For a file-handle value or layout, the test runs
on the handles `name_to_handle_at(2)` returns on each filesystem that uses it:
the handle has that `handle_type` and a `handle_bytes` equal to the size in
bytes, and the ino and generation the layout decodes equal the file's `statx`
`stx_ino` and the generation the filesystem reports for it
(`FS_IOC_GETVERSION` or xfs's bulkstat). A value of another kind needs a guest
test that reads it back from the running kernel where dcfs uses it and
compares it with the definition. A value or layout no guest test can observe
is not such a value. A value the UAPI headers of the tested kernel or a later
one ship is never such a value: the first paragraph applies.
