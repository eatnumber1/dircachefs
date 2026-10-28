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
| `/usr` | the host's, read-only; `/bin`, `/sbin`, `/lib`, `/lib64` link into it |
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
  that, not here.
- `--new-session` protects the caller's terminal from TIOCSTI injection; it
  also detaches the command from the controlling terminal.
- The SBOM class needs no change: the Alpine packages are already testonly
  components, and the launcher is a harness tool outside the shipped
  `//dcfs:main` binaries (the docstring of `tools/sbom/sbom.py`: the shipped
  set is the external repositories of the dependency graph of `//dcfs:main`
  and `//dcfs:main_static`; the Alpine repositories are test-only pins).

## 8. Later slices (a suggestion; nothing here implements them)

1. A rootfs of our own in place of the host's `/usr` and `/etc`.
2. Per-lane output bases, if the shared cache's contention shows.
3. A foreman backend that starts its agent through the launcher.
