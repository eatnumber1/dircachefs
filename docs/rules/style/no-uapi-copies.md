---
id: rule-no-uapi-copies
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
waits_for: [F1095]
section: 1.1
order: 70
layout: bullet
title: No copies of UAPI definitions
index: style
index_order: 80
index_with: include-what-you-use
---

Code must not copy a UAPI definition. When a kernel header lacks a UAPI
definition, an author must change the pin of the kernel headers. Code may
define a kernel value that no package ships in one place. A guest test must
check the kernel value.

<!-- background -->

**No copies of UAPI definitions.** The pinned sysroot's headers
(`<linux/fs.h>` and the rest of trixie's linux-libc-dev, step 7.1b, and the
headers of the -dev packages pinned into the sysroot) are the only source of a
kernel constant, struct or ioctl number: no `#ifndef FS_IOC_...` shim, no
local `struct` mirroring a UAPI one. A definition that is missing means the
pin is too old or the package that ships it is not pinned: raise the pin, or
pin the package, and do not paste the definition (step 7.1d removed
dcfs's `fsuuid_compat.h` and the `FS_CASEFOLD_FL` shim of `casefold_helper.c`).
One shim remains, in bedrock: the `FS_IOC_SHUTDOWN` definition in its
`testutil.c`, because the pinned sysroot's `<linux/fs.h>` (6.12) predates it;
it goes when the pin is raised.

Another exception, a lasting one, is a value the kernel keeps to itself (Main's
ruling, 2026-11-18, row F1092, under principle settles question and russ's
[kernel headers match the tested
kernel](/docs/rules/style/kernel-headers-match-test-kernel.md): the remedies
above, raise the pin or pin a package, cannot supply a value no pin ships). It
is a value or a struct layout the kernel defines only outside its UAPI (in no
header under `include/uapi/` of the tested kernel or a later one) and that no
userspace library's -dev package of Debian trixie, the sysroot's suite, ships: a
search of trixie's Contents index for the name of the file that defines it (the
files cited below) finds, outside kernel build trees such as `linux-headers-*`,
no header that defines the value. The search is by file name, not kernel path,
because a package may ship a kernel header under its own path, as xfslibs-dev
ships the kernel's libxfs `xfs_fs.h` as `xfs/xfs_fs.h`. Every kernel citation in
this paragraph was read at Linux v6.18, the release tag of the test kernel's
6.18 series, whose patch release floats. Such are the `FILEID_*` handle types,
`include/linux/exportfs.h:fid_type`, and the `i32` layout of `struct fid`,
`include/linux/exportfs.h:fid`; btrfs's `BTRFS_FID_SIZE_*`,
`fs/btrfs/export.c:BTRFS_FID_SIZE_NON_CONNECTABLE`, and its packed `struct
btrfs_fid`, `fs/btrfs/export.h:btrfs_fid`; and xfs's `XFS_FILEID_TYPE_64FLAG`,
`fs/xfs/xfs_export.h:XFS_FILEID_TYPE_64FLAG`, and packed `struct xfs_fid64`,
`fs/xfs/xfs_export.h:xfs_fid64`, which `fs/xfs/xfs_export.c:xfs_fs_encode_fh`
fills: the layouts of the handles `name_to_handle_at(2)` returns. A value a
trixie -dev package ships is no such value: the xfs bulkstat definitions
(`XFS_IOC_FSBULKSTAT_SINGLE`, `struct xfs_bstat`, `struct xfs_fsop_bulkreq`) are
in `xfs/xfs_fs.h` of xfslibs-dev, and dcfs includes the same file from the
pinned xfsprogs archive (`@xfsprogs//:xfs_fs_header`), not from the sysroot,
where the GPL headers beside it would come too ([what may be used of
it](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/licenses/lgpl-header-layouts.md)).
That header's `xfs_fid_t` is the `XFS_IOC_PATH_TO_HANDLE` format, not the layout
of an exported handle, and does not decode one. Such a value or layout may be
defined once (a repo_shape check that one header alone defines these names is
row F1095; until it lands, review applies it), cited where it is defined as
[kernel citation
form](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/kernel-citation-form.md)
says (the exact release read, the path and the symbol), and checked by a guest
test against the running kernel at test time. For a file-handle value or layout,
the test runs on the handles `name_to_handle_at(2)` returns on each filesystem
that uses it: the handle has that `handle_type` and a `handle_bytes` equal to
that type's size in bytes (`BTRFS_FID_SIZE_*` count 32-bit words; a type without
a parent ends before the parent fields, so it is shorter than the packed
struct), and the ino and generation the layout decodes equal the file's `statx`
`stx_ino` and the generation the filesystem reports for it (`FS_IOC_GETVERSION`
or xfs's bulkstat). A value of another kind needs a guest test that reads it
back from the running kernel where dcfs uses it and compares it with the
definition. A value or layout no guest test can observe is not such a value. A
value the UAPI headers of the tested kernel or a later one ship is never such a
value: the first paragraph applies.
