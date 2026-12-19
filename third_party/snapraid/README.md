# SnapRAID v15.2 (pinned): the parity tool russ's file server runs

SnapRAID (snapraid.it, github.com/amadvance/snapraid) is the parity tool of
russ's file server. Row F1613's guest test runs it over disks that dcfs serves,
with its own `snapshot` option (btrfs snapshots in `<disk>/.snapraid/`, made
with BTRFS_IOC_SNAP_CREATE_V2) and no snapper or snapraid-btrfs. It is
test-only: built here as a statically linked `testonly` binary and copied into
the guest of the tests that ask for it (`qemu_cc_test(snapraid = True)`); never
linked into dcfs or shipped.

## Pin

The tag `v15.2`, commit 47e439ddffa41d3f998174d7a5bc416a290ee3cc, built with no
patch. Declared in `MODULE.bazel` (`http_archive` `snapraid`):

- **URL** `https://github.com/amadvance/snapraid/archive/47e439ddffa41d3f998174d7a5bc416a290ee3cc.tar.gz`
  (GitHub's archive of the full commit hash, not of the tag name, so the name
  is as stable as a commit is).
- **Integrity** `sha256-yYjlZN4WFjpIJg4hKABu5kp9SXiW+ZVoCFqLmxrcWqU=`; the hex
  sha256 is
  `c988e564de16163a48260e2128006ee64a7d497896f99568085a8b9b1adc5aa5`
  (`sha256sum` of the downloaded archive, 2026-12-18).

An `http_archive` and not a `git_repository`: the archive of a commit is one
file with a checksum, as every other pin here is. If GitHub ever serves other
bytes for the same commit, the integrity check fails the build, and the pin
moves to `git_repository` at the commit.

## Build

Upstream builds with `./autogen.sh && ./configure && make`. Here
`BUILD.snapraid` (the overlay `http_archive` lays on the source) builds
Makefile.am's `snapraid_SOURCES` with the repository's toolchain, as
`cthon04`'s overlay does for its lock programs:

- `config.h` is `third_party/snapraid/config.h`, written by hand: the answers
  `./configure` gives on x86-64 Linux with glibc (each `AC_CHECK_*` of
  `configure.ac`, with its group named in the file), with `VERSION` and
  `PACKAGE_VERSION` `15.2`. `autover.sh` takes the version from `git describe`,
  and the archive has no `.git`, so a configure of it prints `v0`; Debian's
  package, built from a tarball with no `.version`, printed `vnone`. The line
  the binary prints is `SnapRAID CLI v15.2 by Andrea Mazzoleni,
  https://www.snapraid.it`, which `snapraid_smoke_test` checks.
- The `.c` files that Makefile.am lists as `noinst_HEADERS` (`tommyds/tommy*.c`,
  `murmur3*.c`, `museair*.c`, `spooky2*.c`) are `#include`d by other sources, so
  they are `textual_hdrs`, not compiled twice. Windows and macOS files are
  guarded by their platform macros and compile to nothing.
- Statically linked (`fully_static_link`, glibc), so a guest needs no
  libraries, and without sanitizers (`-fno-sanitize=...`): a separate guest
  process, never linked into dcfs, as `third_party/cthon04`'s binaries are.
  Under the asan and ubsan configs the binary is not fully static (cthon04's
  rule, `_STATIC`), and a guest without Debian's libc cannot run it: no
  sanitized run of a `snapraid = True` test has been made.
  `-w`: upstream code is not held to this project's `-Werror`.
- The btrfs ioctls (`BTRFS_IOC_SNAP_CREATE_V2`, `BTRFS_IOC_SNAP_DESTROY`,
  `BTRFS_IOC_FS_INFO`) come from the toolchain's `linux/btrfs.h` and are system
  calls, so the static binary has them; `snapraid_smoke_test` makes a snapshot
  with it.

When the pin moves, diff `Makefile.am` and `configure.ac` against the old tag:
a new source file goes in `srcs` of `BUILD.snapraid`, a new check in
`config.h`.

## In the guest

`qemu_cc_test(snapraid = True)` installs the binary at `/usr/bin/snapraid`
(`data` pair `../../usr/bin/snapraid`), so no other guest changes. SnapRAID
itself needs no bash and no `/dev/fd`. A config needs two `content` files on
different devices and a parity on a device none of the data disks is on, or
`snapraid` refuses with "same device" (`--test-skip-device` is its hidden
override, which the smoke test uses: its one btrfs disk holds the data, the
parity and the content file).

## Licence

GPL-3.0-or-later (`COPYING`: "The SnapRAID project as a whole, including all its
contributions and modifications to included libraries, is provided under the
GPL-3.0-or-later License"; the RAID library `raid/` is GPL-2.0-or-later, the TommyDS library
`tommyds/` BSD-2-Clause, with `tommyds/tommyhash.c` also MIT: its header cites
LICENSES/MIT, which the pin does not ship).
Test-only and a separate program, never linked into dcfs or a shipped binary:
`tools/licenses.json` declares the repository, `//tools:gpl_link_test` walks
the shipped binaries only, and the binary is `testonly`.

## Updating the pin

1. Set `url` and `strip_prefix` of the `http_archive` to the new commit.
2. Download the archive, `sha256sum` it, set `integrity` (base64 of the
   digest) and the two forms here.
3. Update `VERSION` and `PACKAGE_VERSION` of `config.h`, and the version line
   `snapraid_smoke_test` expects.
4. Compare `Makefile.am` and `configure.ac` with the old tag's.
