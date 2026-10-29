# Wiring a real lane to the Debian rootfs (design note)

F207's last step before a lane is hermetic: a real lane runs in bubblewrap
with the Debian lane set as its root, not the host's `/usr`. Slices 1 and 2
(`rootfs-design-2026-10-28.md`, `lane-sandbox-2026-10-27.md`) made the set
(`@debian_lane//:flat`, a tar), an ext4 image of it for QEMU guests
(`//third_party/debian:lane_rootfs`, from `mkrootfs.py --fixups lane`) and a
launcher that, today, binds `/usr` from the root it runs in. This note answers
how a lane gets the set as a directory on the host, where the change that
starts workers belongs, and what stays out of this slice. Nothing here is built.

Sources read: `bwrap.xml` of bubblewrap 0.12.0 (the pinned `bwrap.static`;
the copy the survey used, lines cited below), `user_namespaces(7)` (the
installed page, read with `zcat`), `tools/agents/lane_sandbox.{h,cc}`,
`lane_sandbox_main.cc`, `foreman_backend.h`, `foreman_owner.cc`,
`foreman_launch.h` and `foreman.py`'s `claude_command`.

## 1. The image cannot be mounted; the lane needs a directory

On the host the launcher runs as the user, not root, so the ext4 image cannot
be loop-mounted; it exists for QEMU guests. `bwrap --ro-bind SRC DEST` binds a
host path read-only (`bwrap.xml:307-309`), so a directory is all the launcher
needs.

**Proposal (Main's lead, kept):** extract `@debian_lane//:flat` once, as the
user, into a content-addressed directory
`~/.cache/dcfs/lane-rootfs/<sha256 of the tar>-v<N>/`, read-only, shared by
every
lane, and give the launcher `--rootfs DIR`.

- The extractor is a new C++ tool (`lane_rootfs_extract`, F187), built on
  the `tar_tree` reader of slice 1 (`third_party/debian/tar_tree.h`): it
  refuses what `ReadTar` refuses.
- **Nothing is written outside the directory.** `LinkProblems` accepts an
  absolute symlink target because it resolves from the tar's root, so a
  member below such a link must land below the root, not at the host path.
  The extractor therefore writes through directory file descriptors, one
  component at a time with `O_NOFOLLOW`, resolving the tar's own symlinks
  itself as `TarTree::Resolve` does (or `openat2` with `RESOLVE_IN_ROOT`).
  Its test has an absolute symlink followed by a member under it.
- **Atomic, and safe to race.** It extracts into `<key>.tmp.<pid>`,
  `rename`s to `<key>` when whole, then removes write permission from every
  file and directory of the tree,
  recursively. If the rename fails because another extractor won (`<key>`
  exists), that is
  success: the loser removes its own temporary directory. A key that exists is
  not extracted again. The key is `<sha256 of the tar>-v<N>`, with `N` the
  extractor's format version: a change to how the extractor writes the tree
  bumps `N` and so makes a new directory instead of leaving an old tree under
  the old key. The extractor is a pure unpacker: it adds nothing the tar
  does not hold.
- **The tar is the image's own, built by Bazel.** What the lane needs beyond
  `@debian_lane//:flat` is made in the image's Bazel build, from pinned
  inputs, as a new rule's output (`:lane_rootfs_tar`: the flat tar plus the
  files below), never by the extractor: the TLS bundle
  `etc/ssl/certs/ca-certificates.crt` from the pinned `ca-certificates`
  package's `usr/share/ca-certificates/mozilla/*.crt` (what
  `update-ca-certificates` would make; it never runs here), and an
  `etc/ld.so.cache` only if the slice 2 guest test shows the loader needs
  one (otherwise the launcher sets nothing, and no cache is made). The same
  rule writes the tar's sha256 to a file beside it
  (`lane_rootfs.tar.sha256`), computed once at build time.
- **Who calls it.** `foreman launch` runs it (it is an "ensure": a no-op when
  the key exists) before it spawns a sandboxed worker, with the tar's path
  and its `.sha256` file from Bazel's runfiles, and fails the launch if it
  fails. The 206 MiB tar is not hashed on every launch: `foreman launch` reads
  the key from the `.sha256` file and looks for the directory. Only when the
  directory is missing does the extractor read the tar, and it hashes it then
  and refuses a tar whose hash differs from the file's. The launcher itself
  never extracts or writes to disk. The interface: the tool prints the
  directory it ensured (key included) on its standard output; `foreman launch`
  records it in `launch.json` as `rootfs`, and the wrapper passes it to
  `--rootfs`.
- **Why not a Bazel tree artifact:** it lives in each lane's output base, so
  each lane would hold its own copy of a set whose tar is 215,811,072 bytes
  (`third_party/debian/README.md:168`; the extracted size is not measured),
  where the
  cache holds one.
- **Why not the ext4 image:** mounting it needs root (no unprivileged
  fallbacks, `AGENTS.md`), and no FUSE ext4 driver is pinned in
  `MODULE.bazel` (not searched further).

## 2. Ownership inside the user namespace

The launcher uses `--unshare-user`; `--uid`/`--gid` set a custom id and
require it (`bwrap.xml:201-208`). Without them the sandbox keeps the caller's
ids (`bwrap.xml:59` implies it; `bubblewrap.c` was not read, so not verified).
Files the user extracted are owned by the user, so inside they are owned
by the same id; a file owned by a host id that is not mapped shows the
overflow id, 65534 (`user_namespaces(7)`, read with `zcat` by the author and not
re-checked by
the reviewer, "Unmapped user and group IDs":
an unmapped id is converted to the overflow user ID, default 65534).

The image's `root:root` ownership and `mount`'s set-uid bit are lost, since an
unprivileged extractor cannot create root-owned files. Not verified: that
nothing a lane runs needs them. No package script runs and nothing is set-uid
on purpose, but the tools were not exercised under it; the guest test of the
extractor slice runs `git`, `python3` and `tar` over an extracted tree as a
non-root user. The lane's checkout is owned by the same user, so git's
ownership check passes. Also not verified: whether `--uid 0 --gid 0` (files
appearing `root:root`, closer to the image) is worth it; the slice probes it
and the default stays the caller's ids.

## 3. The launcher change

Binding the directory read-only on `/` first would not work. bubblewrap
creates missing mount destinations with `mkdir`, and the lane path, `HOME`
and the cache are host-specific, so the image cannot hold them (not confirmed
against `bubblewrap.c`, which was not read; the guest test settles it).
bubblewrap's root is a tmpfs the options build on (`bwrap.xml:50`, "on a
tmpfs"), and the launcher already binds `/usr` and the rest into it while
bubblewrap makes the missing destinations (`bwrap.xml:253`, which also
supports the `mkdir` point above), so
`--rootfs DIR` keeps that shape and changes the source of what is bound:

- `/usr` is `--ro-bind DIR/usr /usr` (today the host's `/usr`).
- For each other top-level entry of `DIR` (`/bin`, `/sbin`, `/lib`, `/lib64`,
  `/var`, `/opt`, `/srv` ...) that is a directory, `--ro-bind DIR/name /name`;
  that is a symlink, `--symlink target name`. The set is not usr-merged
  (`third_party/debian/README.md:168-171`), so `/bin`, `/sbin`, `/lib` and
  `/lib64` are directories and get binds; symlinks occur only where the
  image has them. Not `proc`, `sys`, `dev`, `tmp`,
  `home` or `run`: the launcher mounts onto them (`/proc`, `/dev`, `/tmp`,
  the `HOME` tmpfs, the cgroup files, the lane), and a destination the image
  lacks cannot be created under a read-only bind. `LANE_FIXUPS`
  (`mkrootfs.py`) adds only `proc`, `sys` and `dev`; whether the set holds
  `tmp`, `home` and `run` was not checked. They stay on bubblewrap's writable
  tmpfs root, where bubblewrap creates what is missing. `etc` is not in the
  per-entry rule either (below). The entries come
  from reading `DIR`, not from `kUsrLinks`, which is the host-root rule that
  `AppendRootLinks` applies and which `--rootfs` replaces (a `--symlink` onto a
  directory the image has would fail).
- `/proc`, `/dev` and `/tmp` are as today; so are `HOME` (an empty tmpfs with
  the cache, the lane and the listed credentials), the devices, the cache and
  the environment. `PATH` stays `/usr/bin:/bin`.
- `/etc` is a writable tmpfs (`--tmpfs /etc`, which comes before the binds into
  it, or
  it would hide them; the argv test pins that order too) into which every
  top-level
  entry of the image's `etc/` is bound read-only (or linked, for a symlink such
  as `alternatives`' own links), so a file the image lacks can be added: a bind
  onto a read-only `/etc` could not create its mount point. Of today's
  `kEtcFiles` the launcher then binds the host's `/etc/resolv.conf`,
  `/etc/hosts`, `/etc/nsswitch.conf` and `/etc/localtime` (network and site
  configuration, not software) and `/etc/passwd` and `/etc/group` (so the
  user's name resolves), each over the image's if it has one.
  `/etc/alternatives`
  is the image's own; `/etc/ssl` and `/etc/ca-certificates` are the image's
  too, not the host's. The TLS trust store is made by the image's Bazel
  build (section 1), not by the extractor. The image very likely has no
  `ld.so.cache`: no maintainer script runs in this set
  (`third_party/debian/README.md:248-250`), and libc6's postinst, which runs
  `ldconfig`, is Debian packaging not read here. Without a cache the loader
  uses its built-in directories; whether they include the multiarch paths the
  set uses is not verified. The slice 2 guest test runs the set's dynamic
  programs first. If they fail, the cache is built in the image's Bazel
  build (not by the extractor; `ldconfig -r` chroots, so it needs a different
  tool). If they run, the launcher sets nothing.
- The binds of `DIR` come before `--tmpfs HOME` in the argv:
  `~/.cache/dcfs/lane-rootfs`
  is below `HOME`, and a tmpfs mounted first would hide it. The argv test
  pins the order and the guest test runs a command with the rootfs below
  `HOME`.
- A `rootfs` that is `HOME` or above it, or not a directory, is refused like
  the lane and the cache are. Without `--rootfs` the launcher behaves as
  today; slice 2's guest test uses it that way.

## 4. Where workers are started: the C++ foreman

`foreman.py` is frozen to fixes (`docs/rules/process/foreman-py-freeze.md`,
F267, which narrows F187): `claude_command` and its `Popen` do not change. The
change belongs in the C++ foreman, which forks children in `foreman_owner.cc`
from a `TurnCommand` (`foreman_backend.h:33-43`): `program`, `argv`,
`environment`, `directory` and `stdin_text`.

A sandboxed worker is the backend's `TurnCommand` wrapped by one function:
`program` becomes the launcher's absolute path in the runfiles (the launcher
finds `bwrap` from `argv[0]` by `PinnedBwrap`, `lane_sandbox_pinned.h`, and
`execv` does not search `PATH`, so `argv[0]` is that absolute path too);
`argv` becomes `argv[0]` (the launcher's path), the launcher's flags, `--`,
then the backend's `program` and its `argv[1:]` (its `argv[0]` is the
program's own name, which the launcher's payload does not repeat); `environment`
is reduced to the names `--pass_env` lists (the
launcher's `--clearenv` drops the rest, so `LANG`, `TERM` and `TMPDIR` are
listed by name or are absent in the lane); `directory` is the lane, which the
launcher sets; `stdin_text` is unchanged. `HOME` is an empty tmpfs, so
`~/.gitconfig` and each CLI's state are absent and anything written there
is lost with the run; what a CLI must keep is a `--credential_files` entry or
its slice's decision. That a CLI starts with a read-only credential file alone
is not known; slice 5 finds out. The child's exit code and signal reach the
owner through the launcher as `lane-sandbox-2026-10-27.md` section 5 says
(`Read(events, exit_code)` in `foreman_backend.h` sees the command's code, or
125 for a setup the launcher refuses). A bubblewrap setup failure exits 1,
the same as a payload's 1 (that note, section 5). Slice 2 closes that gap with
bubblewrap's `--json-status-fd FD` (bwrap(1), `bwrap.xml:547-562`):
bubblewrap writes a `child-pid` object when the child is started and an
`exit-code` object when it exits. The slice 2 guest test found that
`child-pid` comes before the mounts are made: a mount that fails still gives
`child-pid`, exit 1 and no `exit-code`. So the reliable mark of a setup
failure is a stream with no `exit-code` object, and one with `exit-code`
carries the payload's own status (the guest test pins this). The launcher keeps `execv` (its PID stays bubblewrap's
monitor), so it cannot read the stream itself: it takes `--json_status_fd N`,
an inherited descriptor, and passes it on; the foreman owner makes the pipe,
reads it, and records which of the two happened in the journal. That the
descriptor survives the launcher's `execv` and the sandbox's `--clearenv` is
tested.
The option is a field of
`LaunchOptions` and of
`launch.json` (`sandbox`, `rootfs`, `credential_files`, `pass_env`; named in
the slice, with the proto/JSON change test first), off by default, so
nothing changes until Main switches lanes on.

The run owner stays outside the sandbox: it journals and signals children
(`foreman_owner.cc`, `formal/foreman.tla`). The child is a session and group
leader (`setsid`, `foreman_owner.cc:257`), and the launcher passes
`--new-session`, which calls `setsid` again. Not verified: that bubblewrap
survives that (`setsid(2)` fails for a group leader, and `bubblewrap.c` was not
read). The wrapper's test starts the launcher under a child made the owner's
way, and fails if it does not run.

## 5. What the lane sees besides the image

- **Caches:** the shared Bazel disk cache is bound read-write at its own path
  (`--bazel_cache`, today's behavior). The repository cache and the read-only
  variant (its `EROFS` and GC questions) are slice 4's.
- **Credentials:** `--credential_files` binds listed files below `HOME`
  read-only (`lane-sandbox-2026-10-27.md` section 6); the foreman passes the
  agent CLI's credential file(s) for the backend it starts. Which file each
  CLI reads is that CLI's slice (5); nothing is assumed here.
- **`/dev/kvm`:** `--devices=/dev/kvm` binds it (`--dev-bind`,
  `bwrap.xml:299`). Access then depends on the host node's mode and the
  caller's groups. Not verified: whether a supplementary group such as `kvm`
  still grants access inside a single-id user namespace, where the group shows
  as the overflow id. QEMU guests have no `/dev/kvm`, so no test in this
  repository can settle it; the first real lane that boots QEMU does, and the
  slice's report records the result on the maintainer's machine.

## 6. The deliberate host inputs

Everything a lane sees comes from the image except this list, which is the
whole of what the host contributes (F207: "passed in deliberately"):

1. Network and identity files: `/etc/resolv.conf`, `/etc/hosts`,
   `/etc/nsswitch.conf`, `/etc/localtime`, `/etc/passwd` and `/etc/group`.
2. The shared Bazel disk cache, read-write, at its own path.
3. The credential files the foreman lists, read-only.
4. `/dev/kvm`, when the foreman lists it.

The lane's own checkout is the work, not an input from the host's software.
`/proc`, `/dev` (minimal) and `/tmp` are made by bubblewrap, and the cgroup v2
files (`/sys/fs/cgroup`) are read-only kernel interfaces. No host `/usr`,
`/bin`, `/lib`, `/etc/ssl`, `/etc/ld.so.cache` or `/etc/alternatives`.

## 7. Order, and what is not in this slice

The set has no Bazel and no agent CLI (slices 3 and 5), so a worker that needs
`bazel` or `claude` cannot run in it yet. The wiring slice delivers the
mechanism and tests it with commands the set has; Main switches real lanes on
when 3 and 5 land. Until then a lane still sees the host's `/usr`
(`lane-sandbox-2026-10-27.md`).

Slices, each test first:

1. `lane_rootfs_extract` (C++): red tests of extraction, the absolute-symlink
   case, escape refusals, the content key, the atomic rename and a lost race,
   the second run doing nothing, a tar whose hash differs from its
   `.sha256` file; a guest test that runs `git`,
   `python3` and `tar` over an extracted tree as a non-root user.
2. `--rootfs` and `--json_status_fd` in the launcher, and the image's Bazel
   rule for the TLS bundle (and the `ld.so.cache` if needed): red argv tests,
   then a guest test that runs a
   command from an extracted directory as `/` (this settles the mount-point
   question above).
3. The C++ foreman's sandbox option wrapping a `TurnCommand`: red tests of
   the argv it builds with a fake backend, and the launch under the owner's
   `setsid`.

Open (answered by the slices, not here): extraction disk use per key and
who evicts old keys (a `--prune` of `lane_rootfs_extract`, run by hand until
Main says otherwise, and how it avoids a key a running lane uses) and who
removes `<key>.tmp.<pid>` leftovers of a crashed extractor; the `--uid 0`
probe; KVM groups;
whether the cache
directory should live under the shared Bazel cache's parent.
