# xfsprogs (pinned): the header `<xfs/xfs_fs.h>`

Why: dcfs asks XFS for a file's attributes with an `ioctl(2)` whose layout this
header has (`docs/rules/licenses/lgpl-header-layouts.md`).

What is here: `BUILD.xfsprogs`, the Bazel overlay for `@xfsprogs` (the
`.orig.tar.xz` of `xfsprogs_6.13.0-2` from the Debian snapshot of
`@bedrock//third_party/debian/README.md`, sha256-pinned in MODULE.bazel). Its one target,
`xfs_fs_header`, is `libxfs/xfs_fs.h` alone. Nothing of xfsprogs is built: the
libhandle that xfstests links is fsgauntlet's.

Licence: LGPL-2.1 (the SPDX line of the header); docs/licenses.md. Nothing of it
is copied into the repository, and the header holds only structures and
constants.
