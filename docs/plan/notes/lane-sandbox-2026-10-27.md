# The one-lane sandbox launcher: lifecycle and limits

Status: the design note of F207.2 (`tools/agents/lane_sandbox.h`, `.cc`,
`lane_sandbox_main.cc`, `lane_sandbox_pinned.*`), written with the code. It
decides nothing that russ has not ruled; it records what the launcher does,
why it is built so, and what it does not do.

## 1. What it is

`lane_sandbox_launcher --lane=DIR -- COMMAND...` runs COMMAND with what one
agent lane needs, by the bubblewrap that `third_party/alpine` pins and
`bwrap_test` verifies (Alpine's bubblewrap-static 0.12.0), found in the
launcher's runfiles. It is not a security sandbox and it is not a rootfs. Since
2026-10-31 (S2-l; russ/Main) its purpose is only that foremen do not step on
each other (problem P2, trimmed by step S2-m;
`lane-containment-model-2026-10-30.md`): the lane writes only its own checkout
and what the model declares (the Bazel caches and the host's gate slots), so
the main checkout and the other lanes are not writable, it has a private `/tmp`
and its own PID namespace, and its Bazel gate shares the host's slots. The
shared Bazel cache is writable by every lane on purpose (the maintainer's
ruling for the first slice). Section 10 is the host-root mode, the only one: the
`--rootfs` mode, the lane image's extractor and its tests were removed in step S3
(2026-10-31). Sections 2 to 9 were written for the earlier modes and say so where
they differ; what they say of `--rootfs` is history.

## 2. What the command sees

The mode of S2-l, the only one since S3 (the rows of the first version that
differed are in section 10):

| Path | What |
|---|---|
| `/` | the host's root filesystem, read-only (`--ro-bind / /`): `/usr`, `/bin`, `/etc` and the rest are the host's own, so a write there is `EROFS` |
| `/sys/fs/cgroup` | the host's cgroup v2 files, read-only, when the host has them |
| `/proc`, `/dev`, `/tmp` | a new procfs of the lane's PID namespace, a minimal devtmpfs, an empty tmpfs |
| the devices of `--devices` | the host's character device nodes the caller listed, below `/dev` (`--dev-bind`; a missing one is refused); none by default |
| `HOME` | an empty tmpfs (the main checkout, the other lanes and the user's files below HOME are not there, `ENOENT`), holding only what is bound into it: the Bazel cache and disk cache (read-write), the bazelisk download (read-only), the lane (if below HOME) and the credential files the caller listed |
| the gate slots | the host's directory, read-write, at its own path, bound after the `/tmp` tmpfs |
| the lane | read-write, at its own path; its parents are empty directories if below HOME |
| environment | cleared; HOME, PATH (`/usr/bin:/bin`), bubblewrap's PWD and the names listed |
| network | the host's (no network namespace) |

A lane, cache or other bound directory that is HOME or above it is refused,
since binding it would show HOME.

## 3. Paths: where they lead, not how they are spelled

Every path the checks look at is resolved with `realpath(3)` first, as
bubblewrap resolves every bind source itself (bubblewrap.c:1655-1667,
"Can't find source path" at :1666). A lane or cache that is a link to HOME,
or a credential file that is a link to a file outside HOME, is refused by
where it leads. The resolved path is the source of the bind and the path as
given is its destination, so the command finds the lane and the cache where
it was told.

The checks and bubblewrap's mounts are not one atomic step. A caller that
lets another user rename a directory on these paths between the two has no
guarantee; the paths belong to the user who runs the launcher.

## 4. Lifecycle and PID ownership

`Exec` replaces the launcher process by bwrap with `execv`. There is no
wrapper that waits, forks or polls. The launcher's PID is bubblewrap's
monitor. bubblewrap (bubblewrap.c of 0.12.0) then makes:

```
launcher PID = monitor   host PID namespace; waits for its child and exits
                         with the child's status
  init                   PID 1 of the new PID namespace; reaps orphans
    payload              PID 2: the command, as given
    ...                  whatever the payload starts, daemonized or
                         reparented: all are in the namespace and are
                         reparented to init
```

`--die-with-parent` is `prctl(PR_SET_PDEATHSIG, SIGKILL)`
(`handle_die_with_parent`, bubblewrap.c:370) in the monitor (:3118), in init
(`do_init`, :610) and in the payload (:3492). A SIGKILL of the launcher PID
kills init, and the kernel kills every other process of a PID namespace whose
init has died (pid_namespaces(7)). So no process inside outlives the
launcher, the daemonized one included. The same holds when the launcher's own
parent dies, since the monitor has the PDEATHSIG too.

The end-to-end proof of this (slice C of F207.2, a QEMU guest test) watches
every process below the launcher by pidfd and waits for their death by
`poll`. A caller that starts the launcher from a test has no supervisor
beyond the guest: when the guest ends, so does everything in it.

## 5. Exit and signal semantics

- Exit status: the payload's, or 128+N when the payload was killed by signal
  N. bubblewrap's own setup failure is also 1, and prints `bwrap: ...` on
  standard error; nothing else tells it from the payload's 1.
- A refusal by this code (a bad path, a missing file, a missing bwrap) is
  exit 125 of `lane_sandbox_launcher`; a usage error is 2. In both the
  command has not run.
- No fallback: when bubblewrap cannot make the user, PID or mount namespace
  (`--unshare-user` is the strict option, not `-try`) it exits and the
  command is not run. Nothing here runs the command by any other means.
- No bubblewrap, or one that is not an executable file, is a refusal: the
  launcher never runs the command without the sandbox, and the pinned
  bubblewrap is found only through the launcher's runfiles (a launcher with
  none refuses unless `--bwrap` names one).
- Signals sent to the launcher PID are not forwarded: the monitor handles
  SIGCHLD alone, by a signalfd (`monitor_child`, bubblewrap.c:509-512).
  SIGKILL, SIGTERM and SIGINT end the monitor and with it everything inside
  by the chain above, without a handler running in the payload. A caller that
  wants the payload to see a signal sends it to the payload.

## 6. Credentials and the environment

The launcher never reads a credential file and never prints one's contents.
The files are bound read-only by path, only when the caller lists them, and
must be regular files below HOME. The only thing it says of one is its path,
in a refusal.

The names given to `--pass_env` are not credentials: bubblewrap receives
each as `--setenv NAME VALUE` in its argv, which a local user reads from
`/proc/PID/cmdline` unless `/proc` is mounted with `hidepid=1` or more (proc(5):
the default is `hidepid=0`, "Everybody may access all /proc/<pid>
directories"). Their values are NONSECRET; a credential is a file in
`--credential_files`. An empty name, or one with an `=`, is refused as not a
valid name (environ(7): entries are `NAME=VALUE`).

## 7. Limits

- No device is named by the launcher: `--devices=/dev/kvm` binds KVM like any
  other node. The launcher's tests make a character device node of their own
  in a QEMU guest and check that it is seen only when listed and opens; the
  guests have no `/dev/kvm`, nested KVM is not claimed, and whether a command
  in the sandbox can use KVM on a real host is checked at the first user of
  that, not here (`lane-acceptance-2026-10-28.md` records it for this
  machine).
- `--new-session` protects the caller's terminal from TIOCSTI injection; it
  also detaches the command from the controlling terminal.
- The SBOM class needs no change: the Alpine packages are already testonly
  components, and the launcher is a harness tool outside the shipped
  `//dcfs:main` binaries (the docstring of `tools/sbom/sbom.py`: the shipped
  set is the external repositories of the dependency graph of `//dcfs:main`
  and `//dcfs:main_static`; the Alpine repositories are test-only pins).

## 8. `--rootfs` (removed in S3) and `--json_status_fd`

Step S3 removed `--rootfs`, `Config::rootfs`, the extractor and
`lane_sandbox_rootfs_guest_test`; what follows of `--rootfs` is history, kept
for what it observed. `--json_status_fd` stays, and its three guest tests (the
exit code follows `child-pid`, a setup that fails has no `exit-code`, a refused
lane writes nothing) moved to `lane_sandbox_guest_test` over the host root: the
failing setup there is a lane at `/proc/PID` of a process of the guest, which the
host root shows and the new procfs of the PID namespace does not. The tests that
ran the launcher as an ordinary user in a guest were dropped with the file (the
guest test is root); `lane_acceptance`'s `identity` check covers an ordinary
user on the host.

Design (history): `lane-rootfs-wiring-2026-10-28.md`, sections 1 to 3 and 6.
Tests (history): `lane_sandbox_argv_test` (every mount and its order) and
`lane_sandbox_rootfs_guest_test` (bubblewrap, as an ordinary user, in a guest).

`--rootfs=DIR` (`Config::rootfs`), a directory the extractor made
(`third_party/debian:lane_rootfs_extract`), replaces the host's `/usr`:

- `DIR/usr` is bound read-only on `/usr`. Each other root-level entry of `DIR`
  that is a directory is bound read-only at its name, a link is recreated
  (`--symlink`), anything else is not shown. Not `proc`, `sys`, `dev`, `tmp`,
  `home`, `run` or `etc`: the launcher mounts onto them.
- `/etc` is `--tmpfs /etc`, then the entries of `DIR/etc` bound into it, then
  the host's `resolv.conf`, `hosts`, `nsswitch.conf`, `localtime`,
  `passwd` and `group` (`--ro-bind-try`) over them; the image's link for one
  of those names is not made, since a bind cannot be laid over the link
  bubblewrap made. The limit of that: for a name the host supplies, the
  host's file wins, so the image's own link (its `localtime`, say) is never
  shown, and where the host lacks the file (`--ro-bind-try` binds nothing)
  the name is absent from `/etc` although the image has a link for it. A
  regular file of the image is bound first and the host's over it, so there
  too the host's wins. The host's
  `ld.so.cache`, `alternatives`, `ssl` and `ca-certificates` are not shown.
- All of it comes before `--tmpfs HOME`, because the extractor's directory is
  below HOME. `PATH` stays `/usr/bin:/bin`. A `DIR` that is HOME or above it,
  that is not a directory, or that has no `usr` is refused like the lane.
- Without `--rootfs` the host's whole root is bound read-only (section 10);
  both modes bound `/sys/fs/cgroup` read-only when the host has it. The
  per-directory binds of the first version (`/usr`, the `/bin` links, the
  host's `/etc` software files) went with the host-root mode; the rootfs
  mode was removed in step S3 with the extractor.

`--json_status_fd=N` (3 or more, an inherited descriptor) is passed as
`--json-status-fd N`; the launcher still `execv`s and never reads it. Observed
with the pinned bubblewrap 0.12.0: `child-pid` is written when bubblewrap has
forked the process that sets the sandbox up, so a mount that cannot be made
(a lane below a directory the rootfs binds read-only) gives `child-pid` and
exit status 1, and no `exit-code`. A payload that exits gives both, with its
own code. So the reader tells a payload's exit 1 from a setup failure by the
`exit-code` object, not by `child-pid`. A refusal by the launcher (125) writes
nothing.

The guest test's rootfs is a tar made by `TarBuilder` of busybox, the probe and
a small `etc/`, unpacked by `lane_rootfs::Ensure` as the ordinary user. The
programs are static, so the dynamic loader and the lane set's glibc are not run
by it. Unprivileged user namespaces work in the guest kernel as it is; nothing
was changed for it.

## 9. Later slices (a suggestion; nothing here implements them)

1. The rootfs of section 8 for real lanes (the foreman wiring): dropped by
   S2-m/S2-l; the rootfs mode was removed in step S3.
2. Per-lane output bases, if the shared cache's contention shows.
3. A foreman backend that starts its agent through the launcher.
4. A nested Bazel acceptance check (a lane runs `bazel test` through the gate,
   the disk cache and the slots): not part of S2-l.

## 10. The host-root mode (step S2-l, 2026-10-31)

Design: `lane-containment-model-2026-10-30.md` (sections 3, 9 and 13) and
`formal/lane_containment.tla`; the model's declared binds are `BBazelisk`,
`BDisk`, `BBazel`, `BSlots`, `BLane` and `BCred`, and the launcher makes those
binds plus the host-side mounts and cgroup files that the model does not
declare: `/proc`, `/dev` and `/tmp`, the `--devices` list and the read-only
`/sys/fs/cgroup` (the model's `h_cgroup`, `formal/lane_containment.tla:69`).
Tests: `lane_sandbox_argv_test` (order), `lane_sandbox_launcher_test`
(defaults and the refusal), `lane_sandbox_guest_test` (a real lane).

The argv of a lane, in order:

1. `--unshare-user --unshare-pid --die-with-parent --new-session --clearenv`,
   the environment (`HOME`, `PATH=/usr/bin:/bin`, the names of `--pass_env`);
2. `--ro-bind / /`: the host's root, read-only. The first mount, so that
   nothing after it is hidden by it;
3. `--proc /proc --dev /dev --tmpfs /tmp`, then each listed device
   (`--dev-bind`) and `--ro-bind-try /sys/fs/cgroup /sys/fs/cgroup`;
4. `--tmpfs HOME`, then the binds into it: the Bazel cache and the disk cache
   (`--bind`), the bazelisk download (`--ro-bind`), the lane (`--bind`), the
   credential files (`--ro-bind`);
5. the gate slots (`--bind`), last, after the `/tmp` tmpfs (and the HOME one,
   for a directory below HOME) that would hide it;
6. `--chdir LANE -- COMMAND...`.

`Config::disk_cache`, `bazelisk_cache` and `gate_slots` are bound when named,
and a named one that is missing or is not a directory is refused like the lane
(`ResolveBoundDirectory`: not HOME or above, a link followed). `Config`'s
defaults are empty; the program (`lane_sandbox_main.cc`) fills them in:

| Flag | Default | When it is not there |
|---|---|---|
| `--gate_slots` | `/tmp/opencode/dcfs-bazel-slots` (`kHostGateSlots`, `tools/agents/bazel_gate.py:47`, `LOCK_DIRECTORY`) | **refused**, exit 125, command not run |
| `--disk_cache` | `HOME/.cache/bazel-disk-cache` (`.bazelrc:35`) | the default is not bound, no refusal; a named one is refused |
| `--bazelisk_cache` | `HOME/.cache/bazelisk` | the default is not bound, no refusal; a named one is refused |

**The refusal (Main's ruling).** A lane that silently has a private view of a
shared thing is the hazard: without the host's slots directory the lane's
`/tmp` is a tmpfs of its own, so its Bazel gate counts slots apart from the
host's and grants two when the host holds one of two (F309; the model's
`private_gate_slots` and `GateCapacityShared`). The launcher therefore starts no
lane without it, and the message names the flag, the directory and
`docs/rules/process/fail-no-answer.md`
(a check that did not run gives no answer). `flock` locks inodes, not
pathnames (`bazel_gate.py:45-46`), so a directory of the same name in the lane's
own `/tmp` would be another lock. There is no `--gate_slots=none`: the word is a
path, and not a directory. The refusal comes after the usage check (a missing
`--lane` is still exit 2) and before the bubblewrap is looked for. It is the
program's, not the library's: `BuildBwrapArgv` binds what it is given and
`Config{}` names none, which the unit tests rely on. An earlier version of the
refusal is in the unmerged step N-c (`lane_sandbox_main.cc`, which also
refused a missing disk cache; the idea is reused, the cache flags are not).

**The disk cache is not refused.** It is performance only, and a lane without
it is slower, not wrong: the bind exists to share it, not to make Bazel's
answers right, so the model treats it as a declared read-write bind and no more
(note section 13, `CacheShared` removed). The launcher binds it when it
exists.

**The bazelisk download** is read-only and optional: "if it does not exist it
is simply not bound; it is not an interference hazard". A lane that finds no
download fetches its own into the HOME tmpfs.

Limits, as in section 7: nothing here is a security boundary. The lane shares
the host's network (no `--unshare-net`; P2 is not network containment) and may
run any host executable. `PATH` is as before, `/usr/bin:/bin`, so a tool
that the host keeps in `/usr/local/bin` or below HOME is not found by name;
that is the next step's to widen if it is needed.

What was read of bubblewrap 0.12.0: the pinned binary's `--help` ("--ro-bind
SRC DEST  Bind mount the host path SRC readonly on DEST"; "--remount-ro DEST
Remount DEST as readonly; does not recursively remount"), `bwrap.xml` of the
v0.12.0 tag (the same `--ro-bind` sentence; it says nothing of submounts), and
`bubblewrap.c` and `bind-mount.c` of that tag: "We always bind directories
recursively, otherwise this would let us access files that are otherwise
covered on the host", with `MS_REC` and a read-only remount of each submount.
So `--ro-bind / /` takes the host's other filesystems along, read-only. That
reading is pinned by `AWritableSubmountOfTheHostRootIsReadOnly`
(`lane_sandbox_guest_test`): the fixture mounts a writable tmpfs at the host
root's `/var` (as `/var` or `/run` is on a real host), with a file in it, and
the lane reads that file and gets `EROFS` writing at `/var/made_inside` and
`/var/lib/made_inside`. There was no fixture before, so the test could not
fail earlier; it was written to pin behavior that already held. Its first run
failed only on a wrong expectation of mine about a newline in the read; both
`EROFS` assertions passed. So a writable submount of the host's root is not a
containment hole. That `--proc`, `--dev` and `--tmpfs` can be mounted over its
submounts and mount points is not stated there; `lane_sandbox_guest_test` shows
it with the real bubblewrap.
