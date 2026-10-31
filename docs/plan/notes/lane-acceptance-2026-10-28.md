# The host acceptance check of the lane sandbox

Status: the note of F207's host acceptance check (the files
`tools/agents/lane_acceptance*`), written with the code. russ (2026-10-28):
"Yes, this is ok with me to run the host acceptance check on the machine. Can
we frame this as a general rule and not a one-off exception?" The general rule
is being recorded through the clerk (not here): a property that exists only on
the host is checked on the host: unprivileged, writing only its own scratch,
opt-in, triggered by its inputs changing, recording commit and result. This
note says how the check keeps each part of it.

Since 2026-10-31 (step S3; russ/Main) there is no lane image: the lane runs on
the host's read-only root (`lane-sandbox-2026-10-27.md`, section 10). Sections 1
to 3 and 5 describe the check as it is now. Section 4 is the record of the
first runs of the check as it was, with the image (the lane tar, the
extraction and the checks `loader`, `usr`, `host-hidden` and `etc`, which are
gone), kept as history; section 6 is the first run of the present check.

Sources read (of the version of 2026-10-28): `AGENTS.md` and the indexes it
names for `tools/` work; `lane-sandbox-2026-10-27.md` (sections 2, 4, 5, 7 and
8); `lane-rootfs-wiring-2026-10-28.md` of branch `step-F207-wire` (sections 1,
5, 6 and 7); `rootfs-design-2026-10-28.md`; the sources `lane_sandbox.h`,
`lane_sandbox.cc`, `lane_sandbox_main.cc`, `lane_sandbox_rootfs_guest_test.cc`,
`testonly/lane_sandbox_guest.h` and `.cc` (all in `tools/agents`),
`lane_rootfs_extract.h` and `.cc` and `BUILD.bazel` (in `third_party/debian`).
For S3: bazelisk's README ("How does Bazelisk know which Bazel version to
run?").

## 1. What it is

`bazel run //tools/agents:lane_acceptance -- --record=PATH`, with `--kvm`,
`--keep`, `--scratch=DIR`, `--commit=HEX` and `--allow_dirty` as options, as
the ordinary user, with the real inputs: the launcher and the pinned
bubblewrap. It runs `lane_sandbox_launcher` on a throwaway lane in its scratch,
on the host's root, and appends one line to `PATH`.

| Check | What it asks of the sandbox |
|---|---|
| `shell` `git` `python` `tar` | `bash -c 'echo ok'`, `git --version`, `python3 -c 'print(1)'`, `tar --version`: the host's, run from its `/usr` |
| `identity` | `id`, `id -u`, `id -g` are the user's; a file `touch`ed in the lane is owned `uid:gid` inside, and is the user's on the host; the host's bash is root's, which the namespace does not map, so its owner reads as the overflow ids `65534:65534` (user_namespaces(7)); the `uid_map` has one id, the user's, length 1 |
| `cgroup` | writing in `/sys/fs/cgroup` fails with "Read-only file system" (skipped where the host has no cgroup v2 files) |
| `exit` | exit 7 gives 7, SIGKILL of the payload gives 137 |
| `status` | the `--json_status_fd` stream has `child-pid` before `exit-code` 0 |
| `kill` | SIGKILL of the launcher, a daemon in a session of its own below it: every process below the launcher is dead (pidfds); fails when a live descendant could not be given a pidfd |
| `bazel` | in the lane, which the check makes a workspace (an empty `MODULE.bazel`) with `.bazelversion` set to VERSION, the workspace's `.bazelversion` read on the host, and no `USE_BAZEL_VERSION`: `bazel --version`, from the host's `/usr/bin/bazel` (bazelisk; `~/.cache/bazelisk` is bound read-only), must print exactly `bazel VERSION`. A host with no `/usr/bin/bazel` records `not_present` and starts no sandbox; a host with bazel but no readable version fails (the check cannot say what to expect). It needs no download when the host has fetched that version, which it has for its own workspace |
| `kvm` (`--kvm`) | `exec 3<>/dev/kvm` inside; the answer is `opened`, `EACCES` or `ENOENT`, as the sandbox gave it, recorded, never asserted. A host with no `/dev/kvm` records `not_present` and starts no sandbox |
| `writes` | the top level of the workspace is listed before and after and is the same |

Why the lane is made a workspace and no variable names the version: a lane has
a `.bazelversion` and a `MODULE.bazel`, and the check asks what a lane does. The
launcher clears the environment, so the version has to come from the file, and
a bazelisk that did not read it would run the latest release. The first host
run wrote only `.bazelversion` into the throwaway lane and got `bazel 9.3.1` for
9.2.0 (log `.review/S3-acc-run1.log`); a first fix passed `USE_BAZEL_VERSION`,
which made the check pass and hid the cause. The cause (section 6, run 4): the
host's bazelisk, v1.25.0 (`/usr/bin/bazel` -> `bazelisk`, dated Dec 2024), reads
`.bazelversion` only in a workspace root, a directory with a `MODULE.bazel` or a
`WORKSPACE`, not in any working directory with the file, which its README
suggests it does. A real lane is a workspace, so it prints its own version.
The check is sound only while the pin differs from the release a bazelisk that
ignores the file would run (the latest, 9.3.1 on this host): if the pin ever
equals it, the check passes for a lane that ignores `.bazelversion`.

Not in this check: see "Not covered yet" (section 5). Its output says so.

## 2. The rules, as code

| Part of the rule | How |
|---|---|
| Unprivileged | refuses to run when the effective or the real uid is 0 (`CheckInvokingUser`); the sandbox is made as that user |
| Its own scratch only | `MakeScratch`: `mkdtemp(3)` mode 0700 in `--scratch`, else `$TMPDIR`, else `/tmp`; the parent is absolute, a directory, owned by the user and not writable by others, or sticky and world-writable (`/tmp`); refused when `realpath` leads into the workspace, `~/.cache/dcfs` or `~/.cache/bazel`. The launcher is given `--lane`, `--bazel_cache` and `--gate_slots` inside the scratch (the default `--bazel_cache` is the user's own, read-write) and the real `HOME`, which it hides. Removed at the end unless `--keep` (`RemoveTree`, which runs `rm -rf` on it and follows no link: the scratch holds only what the check made, with no read-only directory, since the bazel check runs `bazel --version`; `std::filesystem` and `nftw` are banned, and `dcfs/testonly/files.h` is `testonly`) |
| Never writes elsewhere | the argv test (`LauncherFlags`) pins what is named writable; the `writes` check lists the workspace's top level before and after. Not a deep walk of the workspace: `.git` and the `bazel-*` trees would make it costly, and a write below the top level that changes no top-level mtime is not seen. The record file is the one write the caller names |
| Opt-in | a `manual`-tagged `cc_binary`, not a test: it is not built by `//...` and not run by CI. It does nothing unless `bazel run` |
| Triggered by its inputs | the digest is the sha256 of the launcher, the pinned bubblewrap and the check's own binary, each named and length-prefixed (the lane tar was one input before S3, so the first digest after it differs from every earlier one). `--stale --record=PATH` exits 0 when the last parseable line's digest differs (or there is none), 1 when it is current, 2 on an error |
| Recording | `--record` is required. The line: `lane_acceptance/2 commit=C tree=clean\|dirty [allow_dirty=1] digest=D date=T result=PASS\|FAIL\|FAIL-DIRTY checks=name:value,...`. The commit is `--commit` or `git rev-parse HEAD`, and the tree is `git status --porcelain` (empty is clean), both of `BUILD_WORKSPACE_DIRECTORY`, through one interface (`Workspace`; the production `GitWorkspace`). A kept value is the outcome (`pass`, `fail`, `skipped`) or, for `kvm`, the answer. Exit 0 only if every check that gives a verdict passed and the tree rule below holds |
| A record names what ran | The dirty-tree rule, below |

The dirty-tree rule (the "records the commit it ran on" part of
`docs/rules/process/host-acceptance-check.md`: a commit names what ran only if
the tree is that commit). The tree state is read once, before the checks. All
checks run on a dirty tree and are listed. Then:

| Tree | `--allow_dirty` | Record | Exit |
|---|---|---|---|
| clean | no | `tree=clean`, `result=PASS` (or `FAIL` when a check failed) | 0 (1 on FAIL) |
| dirty | no | `tree=dirty`, `result=FAIL-DIRTY` when the checks passed, `FAIL` when one failed | 1 |
| dirty | yes | `tree=dirty allow_dirty=1`, `result=PASS` (or `FAIL`) | 0 (1 on FAIL) |

`allow_dirty=1` is written only when the flag excused a dirty tree: on a clean
tree the flag is not recorded (no exception was used), and such a line is not
a record.

Chosen: the run is recorded as `FAIL-DIRTY` instead of not recording, so the
attempt and its checks stay in the file; it is never a pass. A git that cannot
be run or exits non-zero is a refusal (exit 2), not "clean". The flag is
spelled `--allow_dirty`, not `--allow-dirty`: `ABSL_FLAG(T, name, ...)`
makes the flag `name` the C++ variable `FLAGS_name`, so the name is an
identifier and cannot hold a hyphen (`absl/flags/flag.h`, the comment above
`ABSL_FLAG`). With `--commit` the
commit is the one named but the tree is still the workspace's: naming another
commit does not make a dirty tree clean.

Format change: the tag went from `/1` to `/2`, adding `tree=` and the optional
`allow_dirty=1`. `/1` lines still parse (tree unknown, never written again), so
`--stale` reads records made before the change: a `/1` or `/2` record with the
current digest is current. A `FAIL-DIRTY` record is stale (it checked no
commit), so `--stale` says to run again.

Limits: a kill path that does not end every process makes the check wait
forever on a pidfd (no timer; the death is the event); the tree is read before
the checks, so a change made during the run is not seen.

## 3. Tests

`lane_acceptance_test` (QEMU guest) tests the logic over a fake `Runner`, which
is the same interface the production `LauncherRunner` implements: the refusal as
root, the scratch rules, the digest and the staleness decision, the record line
parsed back, the aggregation (a failing check or a runner error fails the
result; a recorded answer or a skipped check does not decide), the argv, the
facts read from the host's files and `ListDirectory`.
`lane_acceptance_runner_test` runs `LauncherRunner` over fake launchers (shell
scripts) in a guest, kill path included, `RunInSandbox` (the scratch removed
after a run, with a populated tree and a link out of it) and `GitWorkspace` over
a fake `git`
(clean, dirty, the failures). The real launcher on the host's root is only on
the host, by hand: the first run of the S3 version found two things the fake
runner had agreed with (section 6).

## 4. The first run on this machine (2026-10-29 UTC)

Run as the user `russ` by the F207 acceptance worker, with `--kvm` and
`--scratch=/tmp` (the worker's `TMPDIR` is inside the lane, which the check
refuses, as it should). Three runs, logs in `.review/` and the three record
lines in `.review/F207-acc-record.txt`:

1. `F207-acc-run-1-setsid.log`: the kill check failed with the message
   `setsid: command not found`. The lane set has no util-linux `setsid`, and
   the check's own payload asked for it; it was changed to `python3`.
2. `F207-acc-run-2.log`: every check passed, on a tree with that change not
   yet committed (the recorded commit is the one before it).
3. `F207-acc-run-3.log`: every check passed, on the committed code after the
   style fixes. This is the record for the final binary: digest
   `afdd86a0...`, `--stale` says current for it.

Observed, not decided:

- `/dev/kvm` is `crw-rw---- root:kvm` and the user is in `kvm`; inside the
  sandbox `id` shows `groups=1000(russ),65534(nogroup)` (the supplementary
  group is unmapped, so shown as the overflow id) and the open of `/dev/kvm`
  read-write still succeeded: `opened`. The kernel checked the real group, not
  the displayed one.
- `/proc/self/uid_map` inside reads `1000 0 1` (run 3 log: the same three
  numbers, padded with spaces; transcribed right). The first column is the id
  inside, the second the id in the parent namespace as the reader sees it
  (user_namespaces(7): a reader in the same namespace sees the parent's), the
  third the length. So the user is 1000 inside, one id long; that the outside
  id reads 0 would fit a namespace that is a child of another one
  (bubblewrap's own); that is an inference, not checked. `identity` now
  asserts the inside id and the length 1 and shows the outside id; it does
  not assert that.
- bubblewrap's status stream also has `mnt-namespace` and `pid-namespace`
  objects with `child-pid`.

After the dirty-tree rule, on commit `28f306d2` (the host's clock, `date -u`,
read 2026-10-29T04:32:51Z just after), as `russ`, with `--kvm` and
`--scratch=/tmp`, appending to `.review/F207-acc-record.txt`. Both runs ran
all fifteen checks; every one passed and `kvm` recorded `opened`.

1. A clean, committed tree (log `.review/F207-acc2-run-clean.log`, exit 0):

```
lane_acceptance/2 commit=28f306d2916af6e64891d0b798c95242e83aeb25 tree=clean digest=d7a090e769346a8bb9f752dc8b85b1b555127b54f8a69428d3c746fb9b3fc8b3 date=2026-10-29T04:31:30Z result=PASS checks=shell:pass,git:pass,python:pass,tar:pass,loader:pass,usr:pass,host-hidden:pass,identity:pass,etc:pass,cgroup:pass,exit:pass,status:pass,kill:pass,kvm:opened,writes:pass
```

2. The same tree with an untracked `docs/plan/notes/zz-dirty-probe.md` (deleted
   afterwards; `git status --porcelain` empty), no `--allow_dirty` (log
   `.review/F207-acc2-run-dirty.log`, exit 1, last line "the tree has
   uncommitted changes: commit them, or pass --allow_dirty."):

```
lane_acceptance/2 commit=28f306d2916af6e64891d0b798c95242e83aeb25 tree=dirty digest=d7a090e769346a8bb9f752dc8b85b1b555127b54f8a69428d3c746fb9b3fc8b3 date=2026-10-29T04:32:45Z result=FAIL-DIRTY checks=shell:pass,git:pass,python:pass,tar:pass,loader:pass,usr:pass,host-hidden:pass,identity:pass,etc:pass,cgroup:pass,exit:pass,status:pass,kill:pass,kvm:opened,writes:pass
```

The `--allow_dirty` path was tested in the guest, not run on the host.

## 5. Not covered yet

What this check does not show, stated plainly (the rule it follows is
`docs/rules/process/host-acceptance-check.md`; each is a later slice or a
known gap, none is claimed as checked):

- Nested Bazel in the lane: the `bazel` check runs `bazel --version` only,
  from the host's bazelisk; no build or test runs inside the sandbox, so the
  gate, the disk cache and the slots are not exercised by the check (a
  registry or an offline seeding is not built: the earlier idea of it is
  dropped).
- The agent CLIs (`claude`, `opencode`, `agy`): none is started inside it.
- A deeper writes walk: `writes` lists only the workspace's top level, so a
  write below the top level that changes no top-level mtime is not seen.
- The `LauncherRunner` tests (`lane_acceptance_runner_test`) were written with
  the code and have no red: none was seen failing first (a mutated signal
  decode makes one fail). The `GitWorkspace` tests there did have a red, a
  build failure at the commit that added them.
- `main()` (`lane_acceptance_main.cc`: flag handling, the layout, the exit
  codes, the report) has no test; only the host runs of sections 4 and 6
  exercise it.
- The check is not run as root by a test: the refusal as root is tested on
  `CheckInvokingUser`, not through the binary.
- The kill path waits on a pidfd with no timer: a process that never dies hangs
  the check rather than failing it.

## 6. The first runs of the host-root check (2026-10-31, step S3)

As `russ`, with `--record=...`, `--scratch=/tmp`, `--kvm` and `--allow_dirty`
(the tree had uncommitted work), by `bazel run //tools/agents:lane_acceptance`,
on the host (Linux 6.8, `/usr/bin/bazel` bazelisk with 9.2.0 in its cache;
logs in `.review/`):

1. `S3-acc-run1.log`, on the first version of the S3 check (commit 26c1fef8):
   two checks failed that the fake-runner tests had passed.
   - `identity`: the owner of the host's bash, `65534:65534`, not the user's
     `1000:1000`: it is root's, and the user namespace does not map root. The
     check now expects the overflow ids for it.
   - `bazel`: `expected bazel 9.2.0; ... output: bazel 9.3.1`. The first
     version wrote `.bazelversion` in the lane. A direct run inside the
     launcher showed that `bazel --version` printed 9.3.1 with that file in the
     working directory and 9.2.0 with `USE_BAZEL_VERSION=9.2.0`. The first fix
     set the variable; run 4 found the cause and the check no longer does.
   The other checks passed: `shell`, `git` (2.43.0), `python`, `tar` (1.35),
   `cgroup`, `exit`, `status`, `kill` (3 processes watched, none alive after),
   `kvm` `opened`, `writes`.
2. `S3-acc-run2.log`, after the two fixes: every check passed, `bazel` printed
   `bazel 9.2.0`, `kvm` recorded `opened`:

```
lane_acceptance/2 commit=2aaebe00cda82fe2c5cfde7bc4e173ec0472ceeb tree=dirty allow_dirty=1 digest=30a7024e2c5aed7503cecdc3dbb3ef492eaa5f0773f208fa07f2c29c914297ff date=2026-10-31T08:20:31Z result=PASS checks=shell:pass,git:pass,python:pass,tar:pass,identity:pass,cgroup:pass,exit:pass,status:pass,kill:pass,bazel:pass,kvm:opened,writes:pass
```

3. `S3-acc-run3.log`, on the committed tree (commit c8f351e7), no
   `--allow_dirty`, exit 0; the same digest, so the binary is the one of run 2:

```
lane_acceptance/2 commit=c8f351e736dda15bddc42f76675f4dae3b8c6342 tree=clean digest=30a7024e2c5aed7503cecdc3dbb3ef492eaa5f0773f208fa07f2c29c914297ff date=2026-10-31T08:25:54Z result=PASS checks=shell:pass,git:pass,python:pass,tar:pass,identity:pass,cgroup:pass,exit:pass,status:pass,kill:pass,bazel:pass,kvm:opened,writes:pass
```

4. The cause of the `bazel 9.3.1` (fix round, same day). On the host, through
   the real check on the unfixed tree, with a `.bazelversion` of 9.2.0 in the
   scratch lane (`S3f-diag1.log`, `S3f-diag2.log`), `bazel --version` ran in the
   sandbox in the lane with `HOME`, `PATH` and `PWD` as its only variables.
   Ruled out: the file's owner and mode (`-rw-rw-r-- russ`, readable), the
   environment, `HOME`, the working directory (the lane). What decided the
   version was whether the directory was a workspace root, with bazelisk
   v1.25.0 (`Bazelisk version: v1.25.0`):

   | Lane directory | `bazel --version` |
   |---|---|
   | `.bazelversion` only | 9.3.1 |
   | `.bazelversion` and `MODULE.bazel` | 9.2.0 |
   | `.bazelversion` and `WORKSPACE` | 9.2.0 |
   | `.bazelversion` in the parent of a directory with `MODULE.bazel` | 9.3.1 |
   | `.bazelversion` only, `USE_BAZEL_VERSION=9.2.0` | 9.2.0 |

   So the installed bazelisk reads the file only at a workspace root. Bazelisk's
   master finds it with a search from the current directory up (the README and
   the source of master say so), which the installed v1.25.0 does not do. The
   check now creates `MODULE.bazel` and `.bazelversion` in the scratch lane and
   passes no variable; its test (`lane_acceptance_test`, the `bazel` check)
   failed on the script that had the variable.

   Run on the fixed commit 2662693d (tree clean, no `--kvm`, `--scratch=/tmp`;
   log `S3f-real.log`): `bazel` passed with the output `bazel 9.2.0`, and every
   other check passed too:

```
lane_acceptance/2 commit=2662693d96ce163abb7a6334b777d0156dd009e5 tree=clean digest=e3764aa77a4ee3f6c62ebe14b028ecacdcf54d498a181e4b9949c28baaea0fd4 date=2026-10-31T09:08:17Z result=PASS checks=shell:pass,git:pass,python:pass,tar:pass,identity:pass,cgroup:pass,exit:pass,status:pass,kill:pass,bazel:pass,writes:pass
```
