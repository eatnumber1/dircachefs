# third_party/debian: pinned, Bazel-built Debian NFS-test rootfs

Phase 4, part c (`docs/plan/phases/04-pinned-host-tools.md`). The Debian
chroot `test/qemu:nfs_test` runs from (see `test/qemu/guest/nfs.sh` and
`guest/init`'s `dcfs_rootfs=` branch) is resolved, fetched and assembled by
Bazel from a pinned `snapshot.debian.org` timestamp -- not installed on the
host, not checked in, and no longer built once by hand with `mmdebstrap`
into `~/.cache/dcfs` (see "What this replaces" below).

## Pin

- Suite: `trixie` (Debian 13), the suite of the trixie sets below (F1338
  S10 moved the image from bookworm).
- Snapshot timestamps: **`20261006T082722Z`** for `trixie` and
  `trixie-updates` (a published run, picked from that day's listing at
  `https://snapshot.debian.org/archive/debian/?year=2026&month=10`), and
  `20261210T131311Z` of `archive/debian-security` for `trixie-security`.
  rules_distroless takes the newest version across the suites.
- Architecture: `amd64` only (the only architecture any dcfs test runs).
- 137 packages resolved in total: the 23 named in MODULE.bazel's
  `apt.install` below, plus everything they pull in transitively
  (`include_transitive` defaults to `True`). `tools/sbom/debian_sources.tsv`
  must list every resolved package, so regenerate it with the pin
  (tools/sbom/README.md).
- Against the bookworm image this replaced, no named package changed its name;
  `python3-standard-xdrlib` is new (Python 3.13 removed `xdrlib`, which
  pynfs's generated XDR code imports). The image's clock
  (`--source-date-epoch` in `BUILD.bazel`) is the security snapshot's, because
  trixie-security carries packages newer than the 2026-10-06 run.

### Updating the pin

1. Pick a new timestamp from
   `https://snapshot.debian.org/archive/debian/?year=YYYY&month=MM`
   (pick an entry from the listing, not a guessed/rounded timestamp --
   `snapshot.debian.org` only serves the exact runs it published).
2. Update the `uris` value in MODULE.bazel's `apt.sources_list`.
3. `bazel mod deps --lockfile_mode=update` (any other Bazel command now
   fails with "MODULE.bazel.lock is no longer up-to-date": see "Lockfile"
   below), then `bazel test //third_party/debian:version_check_test` --
   this fails, with a diff, if any resolved package's version or any
   .deb's checksum changed; update `packages.lock` and `debs.lock` to
   match (see "Lockfile" below) once the new versions are intentional.
4. `bazel build //third_party/debian:rootfs` and re-run
   `bazel test //test/qemu:nfs_test`.
5. Re-run the full suite (`bazel test //...`).

## Packages

The 23 packages named in MODULE.bazel's `apt.install(dependency_set =
"debian", ...)`, with the reason each is there. (Their transitive
dependencies -- the other 114 of the 137 total -- are not individually
justified here, same as this project does not list every library QEMU or
busybox links against beyond what their own READMEs call out as a direct,
deliberate choice.)

Same package set `mkrootfs-debian.sh` installed (`nfs-kernel-server`,
`nfs-common`, `attr`, `strace`, `util-linux`+`mount`, `coreutils`,
`e2fsprogs`, `procps`), plus `bash` (see below), `iproute2` (a
diagnostic tool kept, as `strace` is), the GNU tools the chrooted guest
scripts' own `require_commands` audits name that no package above
provides (`diffutils`, `findutils`, `grep`, `mawk`), what later phases
need so this image is not re-pinned again
soon (`systemd`/`systemd-sysv`, `xfsprogs`, `btrfs-progs`, `quota`), and
`python3` + `python3-ply` (F1131: the pinned pynfs suite and its
in-guest runner are Python):

- **`nfs-kernel-server`**: `rpc.nfsd`, `rpc.mountd`, `exportfs` -- the
  NFSv4 server side `guest/nfs.sh` exercises. This is also where
  `exportfs` itself comes from (the plan calls it out by name).
- **`nfs-common`**: the client side -- `mount.nfs4`, `rpc.statd`,
  `rpc.idmapd` -- `guest/nfs.sh` uses to loopback-mount dcfs's own NFS
  export.
- **`attr`**: `getfattr`/`setfattr`, for test scripts exercising extended
  attributes through the chroot/NFS path.
- **`bash`**: not in the original package set -- added because
  `guest/init`'s `dcfs_rootfs=` branch does `chroot /newroot /bin/sh
  "/tests/$TEST"`, and this package set otherwise resolves to *no shell at
  all* (confirmed: `tar -tvf` on `@debian//:flat` has no `bin/sh`,
  `bin/bash` or `bin/dash` without it). `mmdebstrap`'s bootstrap always
  included one because Debian's "essential" package set does (`dash`, via
  `apt`'s own `Priority: required` handling); `rules_distroless` resolves
  a pure `Depends`/`Pre-Depends` graph from the packages actually named,
  which turns out not to reach a shell at all from this project's chosen
  21. `mkrootfs.py` symlinks `/bin/sh` to the `/bin/bash` this package
  provides (see "Image assembly" -- same reasoning as the `/etc/mtab`
  symlink: the `update-alternatives` postinst that would normally set
  `/bin/sh` up as part of installing `dash` never runs).
- **`strace`**: diagnostic tool kept from the original script -- it is
  exactly what first found the `/etc/mtab` `rpc.mountd` segfault this
  image's `mkrootfs.py` still works around (see below), and the same
  technique may be needed again for a future nfsd/mountd issue.
- **`util-linux`, `mount`**: `losetup`, `blkid`, `findmnt`, `fstab`
  handling, and (trixie splits it out as its own binary package,
  built from the same source) `/bin/mount`/`/bin/umount` -- needed by
  this step's own package set and by future fstab tests (plan: "util-linux
  `mount` (fstab tests)").
- **`coreutils`**: a GNU userspace (`stat`, `cp`, ...) richer than
  the busybox-only initramfs every other test runs from.
- **`e2fsprogs`**: `mkfs.ext4`/`e2fsck`/`dumpe2fs`, for anything this
  chroot needs to create or inspect an ext4 filesystem at test time.
- **`procps`**: `ps`, `free`, `pkill` -- process inspection inside the
  chroot (`guest/nfs.sh`'s cleanup trap already uses `pkill`).
- **`systemd`, `systemd-sysv`**: not used by `nfs_test` today -- added so
  a later phase's systemd-booting guest and `systemd-analyze verify` can
  use this same pinned image instead of this project re-pinning a second
  Debian snapshot just for that. `systemd-sysv` provides `/sbin/init`.
- **`xfsprogs`**: `mkfs.xfs` and friends, for the same reason.
- **`btrfs-progs`**: `mkfs.btrfs` and friends, for the same reason.
- **`quota`**: `quotacheck`/`repquota`/`edquota`, for the same reason.
- **`diffutils`**: `diff` -- in `guest/nfs.sh`'s `require_commands` (the
  chrooted guest's own audit of the commands it runs), used to compare the
  two normalized `stat` listings it takes of the NFS mount and the backing
  it is checking.
- **`findutils`**: `find` -- in `guest/nfs.sh`'s `require_commands` (and
  the other chrooted scripts'), for walking the trees it lists and checks.
- **`grep`**: in `guest/nfs.sh`'s `require_commands` (log scans).
- **`iproute2`**: `ip` -- part of this package set's original 20, kept for
  inspecting and configuring the guest's interfaces from inside the chroot
  when an nfsd/mountd issue needs network diagnosis (the same
  "diagnostic tool kept" category as `strace`); no guest script calls it
  today.
- **`mawk`**: `awk` -- in `guest/nfs.sh`'s `require_commands` (it splits
  the `md5sum` output); `mkrootfs.py` symlinks `/usr/bin/awk` to it (see
  "Image assembly" -- the `update-alternatives` postinst that would
  normally set it up never runs).
- **`python3`**: F1131 -- the pinned pynfs suite is Python, and the
  differential runner (third_party/pynfs/README.md) runs it and the suite's
  own xdr/xdrgen.py in this guest with it. Python 3.13 removed the stdlib
  `xdrlib` module the generated code imports; `python3-standard-xdrlib`
  (Debian's packaging of the removed module) restores it.
- **`python3-standard-xdrlib`**: the `xdrlib` module, see `python3`.
- **`python3-ply`**: the parser generator pynfs's own README installs
  (`apt-get install ... python3-ply`): `xdr/xdrgen.py` does
  `import ply.lex` / `import ply.yacc`, and PLY is not in the pynfs tarball
  (pynfs's COPYING describes the bundled copy it once shipped; this pin
  takes the distribution package). It generates the suite's XDR modules in
  the guest, once, before the first test run.

## Lockfile

`rules_distroless` 0.9.4 (the latest version on the BCR as of 2026-10-05;
the plan asked for "BCR, latest") resolves packages through Bazel's
module-extension **facts** cache (`module_ctx.facts`, available since
Bazel 9 -- this repository pins Bazel 9.2.0, `.bazelversion`), not through
the older, separately-checked-in `<name>.lock.json` file the
`rules_distroless` README's "Lockfiles" section still documents (that path
-- `apt.lock(into = ...)` plus `bazel run @debian//:lock` -- is explicitly
only taken `if not use_facts` in `apt/extensions.bzl`; confirmed by
reading the extension source at the pinned version). Concretely:

- Every resolved package (name, version, architecture, URL, **sha256**) is
  recorded by Bazel itself in this repository's own already-checked-in
  `MODULE.bazel.lock`, exactly the same way every other `bazel_dep`/
  `http_archive` pin in this project already is (`pjdfstest`, ...) -- there is nothing extra to check in for this to be
  reproducible and auditable; `git diff MODULE.bazel.lock` shows exactly
  what changed on a pin update.
- **`common --lockfile_mode=error`** (`.bazelrc`, R3/L9): Bazel never
  rewrites `MODULE.bazel.lock` silently. Verified by changing the snapshot
  timestamp, and separately by deleting `strace` from `apt.install`: each
  fails the next Bazel command with `MODULE.bazel.lock is no longer
  up-to-date because the usages of the extension
  '@@rules_distroless+//apt:extensions.bzl%apt' have changed`. The facts
  rules_distroless 0.9.4 keeps are part of the extension's recorded
  result in `MODULE.bazel.lock` (`generatedRepoSpecs`: one `deb_import`
  per package with its URL and **sha256**, verified when Bazel downloads
  the .deb), so no separate explicit lock file is needed for enforcement.
  To change a pin on purpose: edit `MODULE.bazel`, run
  `bazel mod deps --lockfile_mode=update`, and refresh the two checked-in
  lists below.
- `third_party/debian/packages.lock`: the 23 explicitly requested
  packages' resolved versions (name and full Debian version, epoch
  included), checked against the live resolution
  (`@debian//:dpkg_status`) by `//third_party/debian:version_check_test`.
- `third_party/debian/debs.lock` (R3/L9): every .deb of the `debian`
  set, the transitive ones too (137 lines of `<file name> <sha256>`), the human
  reviewable form of what `MODULE.bazel.lock` records, so a pin change shows
  up as a plain-text diff. `version_check_test` compares it with
  `MODULE.bazel.lock` (through `scripts/lock_debs.sh`); regenerate with
  `sh third_party/debian/scripts/lock_debs.sh MODULE.bazel.lock debian >
  third_party/debian/debs.lock`. (The live resolution cannot be queried for
  the transitive packages from Bazel: only the 23 named ones have targets
  visible from the root module, so for those versions are checked live and
  for the rest the lock file is what is compared.)

## Image assembly

`BUILD.bazel`'s `:rootfs` genrule runs `scripts/mkrootfs.py` against
`@debian//:flat` -- `rules_distroless`'s own `flatten` rule, which merges
every resolved package's `data.tar` (post-processed by its `deb_postfix`
rule; no `mergedusr` rewriting applied -- trixie is merged-usr: its packages
ship files under `/usr` only and base-files' links `./bin -> ./usr/bin`,
`./sbin`, `./lib`, `./lib64` are in the tar, confirmed by `tar -tvf` on
`@debian//:flat`) into one tar, deduplicating directory entries. `mkrootfs.py` (Phase 24; it replaced a
shell script around `mke2fs -d <tarball>`) then:

1. Unpacks the tar into a scratch directory, entry by entry and in order.
   Every parent directory is resolved through the symlinks the tar itself
   holds, lexically and inside the scratch directory (an absolute target
   means the image's root, never the host's), so an entry cannot reach
   outside it; a directory the tar lacks is created, as `tar -x` would
   (`@debian//:flat` has `./var/lib/dpkg/status` and no `./var/lib/dpkg`).
   Hard links are made as hard links (`perl`/`perl5.36.0`,
   `perlbug`/`perlthanks`).
2. Adds the six things a complete Debian install's maintainer scripts would
   normally set up, which never run here (neither `rules_distroless` nor this
   project's assembly runs any package's postinst, matching `mmdebstrap
   --variant=apt`):
   - `/etc/mtab` -> `/proc/self/mounts` -- normally the `mount` package's
     postinst; `rpc.mountd`'s crossmnt handling does
     `openat("/etc/mtab")` unconditionally and, when it is missing,
     dereferences NULL (a reproducible SIGSEGV).
   - `/bin/sh` -> `/bin/bash` -- normally `dash`'s postinst via
     `update-alternatives` (this project installs `bash`, not `dash`; see
     the `bash` entry under "Packages"). `guest/init` chroots in and runs
     `/bin/sh`.
   - `/usr/bin/awk` -> `mawk` -- normally `mawk`'s own postinst via
     `update-alternatives`.
   - `/etc/exports` (empty) -- `exportfs(8)` refuses outright if it's
     missing entirely; `guest/nfs.sh`'s own `exportfs -o ...` call adds
     the one export it needs at runtime.
   - `/var/lib/nfs/etab` (empty) -- `exportfs` reads it and fails with
     "can't open /var/lib/nfs/etab for reading" when it is missing;
     trixie's nfs-kernel-server postinst makes it (bookworm's package
     shipped it).
   - `/usr/local/bin` -- `guest/init`'s `dcfs_rootfs=` branch copies
     `dcfs`/`fhtest`/`testutil` there; no package in this set creates it
     (normally `base-files`' job, and nothing here depends on
     `base-files` either directly or transitively).
3. Runs `mke2fs -q -t ext4 -d <directory>` (Debian's, through the glibc loader;
   fixed UUID, hash seed and clock, `E2FSPROGS_FAKE_TIME`). `MKE2FS_CONFIG`
   points at the checked-in `//third_party/e2fsprogs:mke2fs.conf` (R3/L5), so
   the image's ext4 features never depend on the host's `/etc/mke2fs.conf`;
   `ownership_test` also checks that `metadata_csum_seed` and `orphan_file`
   (which this machine's `/etc/mke2fs.conf` lacks) are present.
4. Runs `debugfs -w -f` with a `set_inode_field` line for the mode, uid and
   gid of every inode, taken from the tar (see "Ownership").

### Ownership

Every file in the resulting image has **real** `root:root` (or whatever
other owner/setuid/setgid bits the originating `.deb` payload set)
ownership -- not the uid/gid that ran the Bazel action that assembled it.
`//third_party/debian:ownership_test` checks this directly on the real image
(`debugfs stat` on `/`, `/etc/os-release`, `/usr/sbin/rpc.nfsd` and
`/bin/mount`, plus `/bin/mount`'s setuid bit), and
`//third_party/debian:mkrootfs_test` checks ownership, modes, hard links,
symlinked parents, the fixed-up paths and reproducibility on a small tar.

A Bazel action has no privilege to `chown(2)` to an arbitrary uid/gid (and
`fakeroot` does not work inside the sandbox's single-entry user namespace:
the kernel rejects the `chown(2)` with `EINVAL`, not the `EPERM` fakeroot
knows how to fake). An extracted tree therefore carries the builder's
ownership, and `mke2fs -d <directory>` copies it. Until Phase 24 the image
was made with `mke2fs -d <tarball>` (e2fsprogs 1.47.1 and later, through
libarchive), which reads each entry's uid/gid/mode from the tar header and
needs no privilege; Debian's mke2fs is built without libarchive, so
`mkrootfs.py` makes the filesystem from a directory and then sets every
inode's owner, group and mode with `debugfs`, which writes the image file
directly. In `@debian//:flat` all but four entries are `root:root`
(`/var/local` is `root:staff`; `chage`, `expiry` and `unix_chkpwd` are
`root:shadow`), but the extracted directory has the builder's owner on all
of them, so every inode is set. On the pin of 2026-10-06 the new image listed
8715 paths with the same type, mode, owner, group and size and the same hard
link groups as the one `mke2fs -d <tarball>` made, and a `debugfs rdump` of
both trees was identical.

`debugfs` exits 0 after a command fails, so `mkrootfs.py` treats any output
besides the echoed commands as an error.

### Host tools

`tar` is not needed: Python reads the tar. `mke2fs` and `debugfs` are
Debian trixie's (`//test/env:mke2fs`, `//test/env:debugfs`), run through
`debian_tool` wrappers.
Nothing here needs root, network access or a loop mount.

The image is 768 MiB nominal (`mkrootfs.py`'s `--size`, matching the old
script's headroom ratio -- about 245 MiB of actual package content,
leaving room for `/cache/dcfs.db` and whatever `nfs_test` writes during a
run, since `run-qemu.sh` copies this cached image into each test's own
`$TEST_TMPDIR` rather than attaching it directly).

## Test

`//third_party/debian:version_check_test` (host-side, no root, no kernel --
same spirit as the trixie sets' version checks) extracts `@debian//:dpkg_status`'s synthesized
`/var/lib/dpkg/status` (scoped to just the 23 explicitly requested
packages) and fails with a diff the moment any of their resolved versions
drifts from `packages.lock`. Before `third_party/debian/BUILD.bazel`
existed, this failed outright (`no such package 'third_party/debian'`);
see this step's commit log for the exact output.

`//third_party/debian:ownership_test` (host-side, no root, no kernel --
`debugfs stat`) is the real regression test for this step's "Ownership"
section: before the image had real ownership, this
failed with `/etc/os-release` (and every other file) reporting `User:
1000 Group: 120` -- the build uid/gid, not root (see this step's commit
log for the exact failing output); it now confirms `/`, `/etc/os-release`
and `/usr/sbin/rpc.nfsd` are `root:root` and `/bin/mount` is both
`root:root` and setuid.

`//test/qemu:nfs_test` (`test/qemu/BUILD.bazel`) is the real end-to-end
check: it now takes its `rootfs` from `//third_party/debian:rootfs`
instead of the old `@kernel_image//:rootfs_debian.ext4` symlink-to-
`~/.cache` target (see `test/qemu/kernel.bzl`, `test/qemu/README.md`).

## What this replaces

`test/qemu/scripts/mkrootfs-debian.sh` (deleted by this step): a
`mmdebstrap --mode=unshare` run against the live `bookworm` mirror,
invoked once by hand into `~/.cache/dcfs/rootfs-debian.ext4` and exposed
to Bazel by `test/qemu/kernel.bzl`'s `kernel_image` repository rule
symlinking it in (a `DCFS-ROOTFS-MISSING` placeholder otherwise). Two of
its real findings are still true and still handled, just in a different
place now:

- The stale `debian-archive-keyring`/`NO_PUBKEY` problem: moot here --
  `rules_distroless` fetches each package directly, by URL and `sha256`,
  from the pinned snapshot; nothing here ever verifies an `InRelease`/
  `Release` GPG signature, since the per-package hash already pins exactly
  the bytes used (the same trust model this project's other
  `http_archive`-pinned dependencies already use).
- `/etc/mtab`: still missing for the same underlying reason (no package's
  postinst ever runs), so `mkrootfs.py` still symlinks it by hand -- see
  "Image assembly" above.

Two of its findings do not apply any more:

- The unprivileged tar-extract-to-ext4 uid-mapping dance
  (`/etc/subuid`/`/etc/subgid`, `unshare --map-user=0 --map-users=...`):
  not needed, even though this image now does end up with real
  `root:root` ownership (see "Ownership" above) -- `mkrootfs.py` sets each inode's
  uid/gid with `debugfs` (and, before Phase 24, `mke2fs -d <tarball>` read
  them from the tar header), with no `chown(2)` call and therefore no
  id-mapping problem to solve in the first place; the old script's unshare/subuid
  dance existed specifically to make an unprivileged `chown(2)` to an
  arbitrary uid succeed, a step this approach never needs.
- Excluding `./dev/*` from the tar extraction (real device nodes can't be
  created unprivileged): moot, since no package in this set ships any
  (`tar -tvf` on `@debian//:flat` has zero `b`/`c`-type entries --
  confirmed, modern Debian packages don't ship static device nodes,
  `udev`/`devtmpfs` creates them at boot). `guest/init` still bind-mounts
  the real `/dev` over the chroot before using it, unchanged.

## Trixie: host tools and guest userland (F1338)

Debian 13 (trixie) packages for the test environments, which left Alpine
(`docs/plan/notes/F1338-guest-distro/plan-2026-12-15.md`). The kernel builds
(`third_party/linux`, UML and the QEMU kernels) use the kbuild wrappers and the
libelf, zlib and zstd of `:trixie_host_tree` since S2b (the `kbuild` parameter
of `linux_kernel`, `//third_party/debian`); S5 and S7 switched the tests over
and S11 deleted Alpine. A genrule's `tools` carry no runfiles, so a
wrapper's `DefaultInfo.files` hold everything beside it (`NAME.cfg`,
`NAME.d/...`), and the kernel build lists `:trixie_host_tree` as a tool too.
No trixie package ships `libeu.a` (elfutils' internal library), so
`third_party/linux/qemu/eu_search.c` stays. The
measurements behind the design are in `s0-m1-m7-2026-12-15.md` (M1: the glibc
loader runs the tools; M7: rules_distroless with trixie and tree artifacts).

### Pin and sets

`trixie` and `trixie-updates` come from
`snapshot.debian.org/archive/debian/20261006T082722Z`, `trixie-security` from
`archive/debian-security/20261210T131311Z` (the run of the sysroot libc6 in
`MODULE.bazel`). One instance of rules_distroless's `apt` extension resolves
all four dependency sets (the NFS rootfs set `debian` above is the first). Its
bookworm predecessor needed a second, isolated instance
(`isolate = True`, `--experimental_isolated_extension_usages`) while the
bookworm and trixie sources shared the extension; both are gone with it.

Four more `apt.install` dependency sets, each an explicit package list
(`include_transitive = False`):

- `trixie_host` (158 packages): the tools that run on the host through the
  glibc loader. QEMU (`qemu-system-x86`, `qemu-utils`), `e2fsprogs`,
  `xfsprogs`, `btrfs-progs`, `busybox-static`, `gawk`, `patchelf`, `dwarves`
  (pahole), and the kernel build tools of the plan's kbuild row: `bc`,
  `binutils`, `bison`, `flex`, `m4`, `make`, `perl`, `patch`, `coreutils`,
  `diffutils`, `findutils`, `grep`, `sed`, `tar`, `gzip`, `xz-utils`,
  `libc-bin` (getconf), `libelf-dev`, `libzstd-dev`, `zlib1g-dev`. The name
  `make` resolves to `make-guile` (the resolver takes the package that
  provides the name; `make=VERSION` is refused), so guile's libraries come
  with it.
- `trixie_guest` (34): what the guest runs: `busybox-static`, `e2fsprogs`,
  `xfsprogs`, `btrfs-progs`, `strace`, `dmsetup`.
- `trixie_xfstests` (159): the xfstests userland, by Debian names: `acl`, `attr`, `bash`, `bc`, `bsdextrautils` (hexdump),
  `debianutils` (which), `dmsetup`, `file`, `fio`, `gawk`, `libaio1t64`,
  `libcap2-bin`, `mount`, `numactl`, `perl`, `procps`, `psmisc`,
  `util-linux` (losetup, lsblk, findmnt, flock, fstrim, setarch),
  `uuid-runtime`, `xz-utils` and the coreutils family.

- `trixie_python` (21): the python3 of the kernel builds and nothing else
  (F1541): `python3.13-minimal`, `libpython3.13-minimal`,
  `libpython3.13-stdlib` and the libraries of its extension modules
  (`libexpat1`, `libssl3t64`, `libsqlite3-0`, `libreadline8t64`, ...). The
  kernel's `resolve_btfids` runs `scripts/bpf_doc.py` for BTF. Its tree,
  `:trixie_python_tree`, is a tool of the QEMU kernels' build only, and the
  `:python3` wrapper runs `usr/bin/python3.13` with `PYTHONHOME`, no script
  directory and no user site on `sys.path`, and `sitecustomize` dropping every
  other entry and making `sys.executable` the wrapper (the way perl's
  `DebianConfine` does). `host_tools_test` asserts all of it;
  `trixie_python_closure_test` checks the interpreter and every module of
  `lib-dynload`. No host tool, guest tree or UML kernel has it. Its 25 `.deb`s
  are in `trixie_python.lock` (with `trixie_python_packages.lock` and
  `version_check_trixie_python_test`), part of `:sbom_debs`; all are in the
  rootfs's `debs.lock` too, so the SBOM needs no new row.

The lists are in `MODULE.bazel` and, as the data a tree is made from, in
`trixie_packages.bzl`. They are the closure of the plan's packages less what
is left out on purpose:

- python3 and the libraries only it needs: `xfsprogs` depends on it for
  `xfs_scrub_all` and `fio` for its plot scripts; no tool of ours runs them.
- systemd and `libsystemd-shared`: `uuid-runtime` depends on
  `systemd | systemd-standalone-sysusers`, and the resolver takes the first.
- dpkg, debconf, tar and apt's libraries: nothing installs a package.

`trixie_lists_test` fails when the two copies of a list differ and when a
snapshot bump gives a listed package a dependency that is neither listed nor
in the test's `NotNeeded()`. rules_distroless's `:flat` of a set holds
everything a listed package depends on (python3 included), so trees are made
from the listed packages' `:data` alone.

- `trixie_xfstests_build` (5): `libacl1-dev`, `libattr1-dev`, `uuid-dev`, `libgdbm-dev`
  and `libgdbm-compat-dev`: the static libraries and headers that link two
  xfstests programs (`//third_party/xfstests:dev_files`). `:trixie_xfstests_build_tree`
  is an input of those builds only; no image has it.

### Locks and the SBOM

`trixie_host.lock` (174 `.deb`s), `trixie_guest.lock` (64) and
`trixie_xfstests.lock` (172) and `trixie_xfstests_build.lock` (19) list, as `debs.lock` does for the NFS rootfs,
every `.deb` Bazel fetches for the set: the listed packages and everything
`depends_on` reaches, python3 included (`scripts/lock_debs.sh
MODULE.bazel.lock <set>`). `version_check_trixie_*_test` (`version_check.sh`,
as for the rootfs, with `trixie_*_packages.lock` for the named packages'
versions) fail when MODULE.bazel.lock and a lock differ.

`tools/sbom` reads the union with `debs.lock` (`:sbom_debs`: 243 `.deb`s;
the three
sets hold 222, 116 of them also in the rootfs), so each is an SBOM entry
under its source package. A package with no row in
`tools/sbom/debian_sources.tsv` fails `//tools/sbom:sbom_test`. After a
snapshot or list change, regenerate the locks, then the rows (the rule is in
`tools/sbom/README.md`).

### Two host trees

`:trixie_host_tree` has every package of `trixie_host` and is visible to the
kernel builds alone. `:trixie_test_tree` has the packages of it that tests and
image builders run something of (`TRIXIE_TEST`: QEMU, the file-system tools,
the programs of `//test/qemu:host_tools`): each guest test has it in its
runfiles, where every file costs an executor a link and an unlink per test.
To add a tool, add its packages there and its program to `_TEST` in
`trixie.bzl`; `test_tools_closure_test` names a missing library.

### debian_tree and debian_tool

`debian.bzl`:

```python
debian_tree(
    name = "trixie_host_tree",
    debs = ["@trixie_host//%s:data" % p for p in TRIXIE_HOST],
)
debian_tool(name = "make", tree = ":trixie_host_tree", path = "usr/bin/make")
```

`debian_tree` unpacks the data tars with `tar` and runs `tree_links` over the
result (`tree_links.h`). Bazel judges symlinks in a tree against the
executor's own file system, so absolute links into the tree become relative
ones, links to nothing are dropped, and so are empty directories (a remote
executor does not keep them, so a link to one would dangle there) and the
links to them. Each rewrite and drop is listed in `NAME.report.txt` (output
group `report`; `//third_party/debian:trixie_reports`). `tar` leaves out
documentation and translations, and the merged-usr links (`/bin`, `/lib`,
`/lib64`) that base-files carries: a consumer of a tree artifact gets each
directory link expanded into a copy, and a guest image makes them itself.

`debian_tool` is a loader wrapper for glibc: `usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 --library-path
TREE/usr/lib/x86_64-linux-gnu:TREE/usr/lib --argv0 NAME PROGRAM`, with
`LC_ALL=C` and `LD_PRELOAD`, `LD_LIBRARY_PATH` cleared. It is `debian_exec`
(C++, `debian_exec.cc`) under the tool's name, with its settings in
`NAME.cfg` beside it, and finds the tree from its own path. `trixie.bzl`
declares one wrapper per host tool (`:mke2fs`, `:qemu-system-x86_64`,
`:make`, ...). Settings per tool: QEMU gets one `-L` per data directory
(`usr/share/qemu`, `usr/share/seabios`) and `QEMU_MODULE_DIR`; `perl` gets
`PERL5LIB`; `bison` and `flex` get `M4` (the `:m4` wrapper), `bison` also
`BISON_PKGDATADIR`.

Each wrapper is named for the command it runs, and each tool of
`test/env/BUILD.bazel` points its alias at one: `qemu_system`
to `:qemu-system-x86_64`, `qemu_img` to `:qemu-img`, `mke2fs`, `debugfs`,
`busybox` and `gawk` to the same names, `mkfs_xfs` to `:mkfs.xfs`,
`mkfs_btrfs` to `:mkfs.btrfs`. `qboot` is `usr/share/qemu/qboot.rom` of
`:trixie_test_tree`; the `*_root` trees and `xfstests_userland` are for the
guest cpio that S7 builds from `:trixie_guest_tree` and `:trixie_xfstests_tree`.

### Tests

- `closure_check_test`: the closure check finds a library, or the loader,
  deleted from a tree. A library missing from the tree is taken from the host
  silently, so `host_tools_closure_test` runs `closure_check` (`ld.so
  --list`) over every wrapped program, and `trixie_guest_closure_test` and
  `trixie_xfstests_closure_test` over every ELF program of those trees (with
  `usr/lib/x86_64-linux-gnu/ceph`, fio's RUNPATH).
- `host_tools_test`: every wrapped tool does something real. Run it with
  `--config=remote` (an executor) and without (this machine): a tag
  `no-remote-exec` for a local copy is not allowed (`tools/cache_trust_allow.txt`
  only shrinks). Versions are checked to the series only. A QEMU data or module
  file missing from the tree is found only on an executor: the host's own copy
  hides it.
- `tree_links_test`, `tree_shape_test`, `trixie_lists_test`.

### Bumping the snapshot

1. Change the `uris` of the three trixie `sources_list` calls in
   `MODULE.bazel` to timestamps of runs `snapshot.debian.org` published.
2. `bazel mod deps --lockfile_mode=update`.
3. `bazel test //third_party/debian:all`. `trixie_lists_test` names a new
   dependency: add the package to the list in `MODULE.bazel` and in
   `trixie_packages.bzl`, lock again, or put it in `NotNeeded()` with a
   reason. `host_tools_test` checks series only (QEMU 10.0, e2fsprogs 1.47,
   xfsprogs 6, btrfs-progs 6, pahole 1, perl 5.40): a new series is a
   decision, change it there and in `trixie.bzl` (`PERL5LIB` names perl 5.40).
