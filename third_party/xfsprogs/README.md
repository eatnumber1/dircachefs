# xfsprogs (pinned): libhandle for xfstests' t_immutable

Why: `src/t_immutable` of xfstests (generic/079) checks immutable and
append-only files through the file system; on an XFS file system it also
opens them by XFS handle, with libhandle's `jdm_getfshandle` and `jdm_open`.
Debian ships libhandle only as a shared library (`libhandle.so.1`, in
`xfsprogs`; `xfslibs-dev` has the headers and a link to it), so the library is
built here, statically like the other test helpers, from the sources of the
same version as the guest's xfsprogs.

What is here: `BUILD.xfsprogs`, the Bazel overlay for `@xfsprogs` (the
`.orig.tar.xz` of `xfsprogs_6.13.0-2` from the Debian snapshot of
`third_party/debian/README.md`, sha256-pinned in MODULE.bazel). It builds
`libhandle/handle.c` and `jdm.c` as a testonly cc_library, and stages the
headers they and `t_immutable` include as `<xfs/...>` in the layout xfsprogs
installs them in. `platform_defs.h` includes liburcu's header for libxfs;
libhandle uses nothing of it, so an empty `urcu.h` stands in. `<uuid/uuid.h>`,
which `xfs/linux.h` includes, is the one of the `uuid-dev` package of
`trixie_xfstests_build`.

Licence: LGPL-2.1 (its SPDX line in each source read), `xfs_types.h` GPL-2.0;
docs/licenses.md. Nothing of it is copied into the repository or linked into
dcfs.
