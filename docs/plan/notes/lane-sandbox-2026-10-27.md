# The one-lane sandbox launcher: lifecycle and limits

Status: the design note of F207.2 (`tools/agents/lane_sandbox.h`, `.cc`,
`lane_sandbox_main.cc`, `lane_sandbox_pinned.*`), written with the code. It
decides nothing that russ has not ruled; it records what the launcher does,
why it is built so, and what it does not do.

## 1. What it is

`lane_sandbox_launcher --lane=DIR -- COMMAND...` runs COMMAND with what one
agent lane needs, by the bubblewrap that `third_party/alpine` pins and
`bwrap_test` verifies (Alpine's bubblewrap-static 0.12.0), found in the
launcher's runfiles. It is not a security sandbox and it is not a rootfs. It
keeps one lane's tree from seeing the main checkout and the other lanes'
trees, and an agent's mistakes from reaching them. The shared Bazel cache is
writable by every lane on purpose (the maintainer's ruling for this slice).

## 2. What the command sees

| Path | What |
|---|---|
| `/usr` | the host's, read-only; `/bin`, `/sbin`, `/lib`, `/lib64` link into it, or, where the host's own is a directory (the lane rootfs is not usr-merged), are bound read-only; with `--rootfs`, the rootfs's (section 8) |
| `/sys/fs/cgroup` | the host's cgroup v2 files, read-only, when the host has them |
| `/etc/...` | the few files of `kEtcFiles`, read-only, when the host has them |
| `/proc`, `/dev`, `/tmp` | a new procfs, a minimal devtmpfs, an empty tmpfs |
| the devices of `--devices` | the host's character device nodes the caller listed, below `/dev` (`--dev-bind`; a missing one is refused); none by default |
| `HOME` | an empty tmpfs holding only the cache, the lane (if below HOME) and the credential files the caller listed |
| the lane | read-write, at its own path; its parents are empty directories |
| environment | cleared; HOME, PATH, bubblewrap's PWD and the names listed |
| network | the host's (no network namespace) |

`/usr` stands in for a rootfs of our own, which this slice does not
implement. A lane or cache that is HOME or above it is refused, since
binding it would show HOME.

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

## 8. `--rootfs` and `--json_status_fd`

Design: `lane-rootfs-wiring-2026-10-28.md`, sections 1 to 3 and 6. Tests:
`lane_sandbox_argv_test` (every mount and its order) and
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
- Without `--rootfs` a root-level directory the host really has (`/bin` in a
  host that is not usr-merged) is bound instead of linked into `/usr`; both
  modes bind `/sys/fs/cgroup` read-only when the host has it.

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

1. The rootfs of section 8 for real lanes (the foreman wiring).
2. Per-lane output bases, if the shared cache's contention shows.
3. A foreman backend that starts its agent through the launcher.
