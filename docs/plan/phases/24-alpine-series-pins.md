# Phase 24 — Test kernel and host-side tools from Alpine, pinned to a series

**Decision (russ, 2026-10-07).** The test kernel and the host-side test
tools come from Alpine's current release branch, pinned to a release
series (e.g. the branch's 6.18 kernel) rather than to a hash, with
integrity from Alpine's package signatures. Spike: `spike-alpine` branch
in lane-2; report in notes/alpine-spike-2026-10-07.md. Libraries linked
into dcfs stay source builds. The systemd guest stays Debian (released
cloud image). dm-dust is dropped (Phase 11 uses error and flakey).

## Design (from the spike's recommendations, simplified by russ 2026-10-07)
**The pin is the Alpine stable branch** (e.g. `v3.22`): a stable branch
carries one kernel series and one major.minor of each tool for its life,
so "series" and "branch" are the same thing. Alpine advancing within the
branch (6.12.0 → 6.12.1, a tool's patch release) must never fail a test or
a job. No version of any package appears in our tree.
1. `alpine_package` repository rule (third_party/alpine/): downloads the
   branch's signed APKINDEX, verifies it with the checked-in Alpine key, takes
   the branch's current version of each named package, downloads the apk and
   verifies its signature and data hash. The resolution lives in the repository
   rule (its result is not recorded in MODULE.bazel.lock, which is in `error`
   mode), or in a module extension marked `reproducible`. The rule writes a
   small `resolved.json` (origin, version) into each repo for the SBOM and other
   tools. No lock file, no exact-version or sha256 escape hatch, no expiry, no
   drift test (russ, 2026-10-07: "they only served each other",
   `docs/plan/log.md`, entry "russ (2026-10-07): Phase 24 simplified"). Bazel
   only re-fetches a repository if its definition has changed, so a developer
   keeps what they fetched until `bazel fetch --force --repo=@alpine_...`
   (documented in third_party/alpine/README.md); CI fetches the Alpine
   repositories fresh each run (it restores a repository cache, not those
   repositories) and so tests the branch's current packages. Dev and CI may
   differ within the series. The weekly schedule skips `fast` and the jobs that
   need it (in `ci.yml`, `fast` is skipped on the `schedule` event by its `if:`,
   and presubmit, coverage, reproducible, mutation-changed, full, xfstests, asan
   and ubsan have `needs: fast`; of `osv`, `noisy` and `sanitizers-weekly` none
   has `needs: fast`; `osv` has no job-level `if:`, and `noisy` and
   `sanitizers-weekly` have an `if:` that admits the schedule, so all three run
   on it, and `osv` fetches the Alpine packages), so a bump that breaks a test
   may show on the next push, in `osv`, in `noisy`'s report or in
   `sanitizers-weekly`; there is no version check. Tests of the rule: a tampered
   index and a tampered apk are refused (signature), a package missing from the
   branch fails with a clear message.
2. Kernel: `linux-virt` of the series; each test declares the modules it
   needs (`modules = [...]` on the test macros), decompressed at initramfs
   build time and loaded by `guest/init` (add insmod/modprobe to the
   busybox fragment, or take busybox-static from Alpine); `boot.sh`
   identity checks relaxed to the series (`6.18.*-virt`). Remove
   third_party/linux's source build and config fragment (keep the option
   list as a test against the Alpine kernel's config: built-in or module,
   never off). FUSE_IO_URING: present in 6.18.
3. Host tools from apk closures run through musl's loader with small
   wrappers: QEMU (`QEMU_MODULE_DIR`, `-L`), e2fsprogs, xfsprogs,
   btrfs-progs, util-linux's mkfs, busybox-static; remove our source builds
   of QEMU, e2fsprogs, libarchive, xfsprogs, btrfs-progs, util-linux, urcu,
   inih, busybox and bc, their pkg-config shims and the exec_file wrappers
   of 6.3b, and the QEMU device-allowlist test (Alpine's QEMU has ~450
   devices; the harness passes explicit devices and `-nodefaults`).
4. SBOM: each repo's `resolved.json` feeds the test-only SBOM as
   `pkg:apk/alpine/<origin>@<ver>?distro=alpine-<branch>`; a test that no
   component is a binary subpackage name (silent false negative otherwise).
5. Within-series variation: dev and CI may see different versions of the
   series; kernel and modules always come from the same apk; nothing
   hard-codes `uname -r` or an exact version (identity checks match
   `6.12.*-virt`, tool version checks match the major.minor).
6. Tests first: the signature tests failing first (tampered index,
   tampered apk); boot_test on the Alpine kernel with the per-test
   module list; the full suite green; cold-build time before/after (the
   kernel's 690 s and the tools' ~900 s disappear; downloads ~100 MB).
Owner: dcfs-investigator for 1-3 (musl wrappers, modules), dcfs-implementer
for 4-6. Order: as soon as possible (russ, 2026-10-07: the tests get much
faster); it runs alongside the guest-memory step and rebases over it
(both touch run-qemu.sh and the macros).

## 24.1 SELinux under Fedora's default policy (russ, 2026-10-18; backlog, not started, low priority, not in a milestone)

russ, 2026-10-18: "Let's add to the backlog somewhere some SELinux testing
with Fedora's ruleset. It's not a feature I need, but Fedora ships it by
default and Fedora is popular."

Scope: a guest test configuration that boots an SELinux-enabled kernel with
Fedora's targeted policy (selinux-policy-targeted) in enforcing mode, and runs
dcfs's mount, xattr (security.selinux labels through dcfs: getxattr, setxattr,
listxattr; the `context=` mount option; file creation labels), credentials and
passthrough tests under it. Known touch points: security_capget can deny
capget (17.2e restored its error path); the security.* xattrs; FUSE's handling
of security labels (fuse_init_security, FUSE_SECURITY_CTX); the daemon's own
domain (unconfined, or a confined type).

First sub-step: find whether an Alpine or hermetic Fedora policy build is
feasible in the QEMU harness, and what the test kernel config needs
(CONFIG_SECURITY_SELINUX, and the policy's userspace tools if any).

Owner: dcfs-investigator for the first sub-step; the implementer after that.

## 24.2 Minimum kernel 6.12: Alpine v3.22 (russ, 2026-10-18; M0, blocked by 24.7-24.11)

Status, 2026-10-24: branch work exists (`cc8dbbd2`, inventory), but
24.4-24.11's defect chain blocks merge. 24.4/24.5/24.6 are merged;
the remaining chain is M1. M0 closes with this merge and the minimum
kernel fast tier green; retain the wider tier validation below.

russ, 2026-10-18: "Minimum kernel 6.12: Alpine v3.22". Facts (2026-10-18): v3.22
ships `linux-virt` and `linux-virt-dev` 6.12.113-r0, supported until
2027-05-01. v3.21 also has 6.12 but ends 2026-11-01; v3.23 and v3.24 are 6.18.
russ's rulings of 2026-10-18: the minimum supported kernel becomes Linux 6.12
LTS (was 6.9; 6.9-6.11 are EOL non-LTS); the test kernel is Alpine's
`linux-virt` 6.12.x from the branch that carries it, patch version floating
(`third_party/linux/README.md`, "Series, not version"); the toolchain's UAPI
headers come from the same branch's `linux-virt-dev` through a genrule ("A
genrule is acceptable"), floating in lockstep with the kernel.
russ, 2026-10-19, on the header part: "Yes. Keep the Debian 6.12 headers."

Header decision (2026-10-19): no genrule. The sysroot's Debian trixie
`linux-libc-dev` 6.12.107 (`MODULE.bazel`, line 501) already matches the 6.12
minimum. UAPI headers do not change within a stable series, and the pin is
major.minor with the patch floating, so the sysroot's headers stay as they are.
Research behind it: `linux-virt-dev` ships raw kernel headers and
`headers_install.sh` but no compiled `unifdef`, so a genrule would need
`unifdef` built or reimplemented, plus `headers_install`'s sed transforms.

Work:

- MODULE.bazel: `alpine_index` branch v3.24 -> v3.22, one branch for every
  Alpine package (the single-pin design); QEMU and the filesystem tools move
  with it.
- `test/qemu/guest/boot.sh`: `6.18.*-virt` -> `6.12.*-virt`.
- `third_party/linux/README.md` and `test/qemu/README.md`: 6.18 -> 6.12, and
  the minimum-kernel text.
- No header work: the Debian sysroot's `linux-libc-dev` (6.12, see the header
  decision above) stays, and no genrule reads `linux-virt-dev`.
- `dcfs/proc_status.cc`: the `USER_NS_INIT_INO` exception, exactly as russ
  wrote it (russ, 2026-10-18; 6.12's headers lack the constant, it entered
  UAPI in 6.17):

  ```
  #ifndef USER_NS_INIT_INO
  #define USER_NS_INIT_INO 0xEFFFFFFD
  #endif  // USER_NS_INIT_INO
  ```

- README: the minimum 6.9 -> 6.12 (the requirements bullet and the badge);
  the "Kernel matrix" bullet, which describes testing the minimum as not yet
  done, is re-checked for the new minimum.
- When 6.12 lands, update every remaining 6.9 floor: the README badge (Kernel
  6.9+), phases/05-ci.md 5.5, phases/13-connected-backing-fds.md,
  phases/15-mount-dcfs-wrapper.md and phases/21-real-hardware-checks.md (grep
  `6\.9` for others).
- Then re-run every tier, and re-baseline what the kernel and tool change
  moves: io and cpu budgets, the xfstests and pjdfstest expected-failure
  lists, `kernel_facts`, and state counts if any. Each re-baseline commit says
  why.
Owner: dcfs-investigator, then dcfs-implementer.

## 24.3 Kernel facts on the latest kernel (russ, 2026-10-23; M4)

russ, 2026-10-23: "Late in the project, let's add a periodic check against
a *non-pinned* latest released kernel (e.g. latest in Alpine) that checks
our kernel facts. That way we know if a fact breaks early." The test
kernel is pinned to an Alpine branch's series (above; 24.2 moves it to
v3.22's 6.12), and `kernel_facts_test_{ext4,xfs,btrfs}`
(`test/qemu/BUILD.bazel`, `test/qemu/guest/kernel_facts_test.cc`) pin what
dcfs relies on from that kernel; they run only in the weekly workflow
(rule-kernel-facts-weekly). A fact the next kernel series breaks is found
only when the pin moves.

Add a periodic job (the weekly schedule of `.github/workflows/ci.yml`, as
its own job) that boots the newest released kernel Alpine ships, not the
pinned one, and runs the kernel-facts tests (and the dcfs tests that cite
a kernel fact, once 25.45's kernel-citation checker can list them) against
it. Read first which Alpine package that is (edge's `linux-virt`, or
`linux-edge`, and whether either is built for QEMU's virtio guests) from
Alpine's own docs, and cite it in the step. The job's kernel floats on
purpose: it is outside the per-push and presubmit tiers, never gates a
merge, and its result names the kernel release it ran (`uname -r`). A
failure opens a follow-up row in `docs/plan/followups/` naming the fact
and the release, decided before the pin moves to that series. `boot.sh`'s
series pattern takes the series from the job, not a literal.

Order: M4 (release candidate), after 24.2 and 25.45 item 1. *Test:* the
job's selection of the kernel, given a fixture APKINDEX, picks the newest
release, and a kernel-facts failure in the job is reported with the
release named (each fails first). Fit: dcfs-investigator (kernel and CI).

## 24.4 A restart after an ext4 shutdown serves what the backing lacks

Status: merged `4db2d76c` (inventory, 2026-10-24). M1; closes a
24.2 blocker, not an independent remaining gate.

Orchestrator's step (2026-10-24). Found by 24.2 on Alpine v3.22's 6.12 kernel
(`step-24.2`, cc8dbbd2): `fault_shutdown_test_ext4` fails. After the backing
ext4 is shut down, the restart recovers 0 dirty rows and the served tree differs
from the backing (`logflush/a/done` served at 5 bytes, the backing file empty).
That breaks behave-like-the-backing: dcfs must never serve what the backing
lacks. The investigator's reading, unconfirmed: ext4's `syncfs` after a shutdown
returns success before 6.15, so a sync point clears the dirty set (see
`docs/design.md`, "A filesystem that went read-only by itself"). Orchestrator's
decision (2026-10-24): fix before 24.2 merges. Say whether newer kernels are
affected too, or whether 6.12 only exposes the bug. *Test:* first, on the 6.12
tier, a test that fails on today's code; a native test of the mechanism where
one can be written. Fit: dcfs-protocol.

## 24.5 fault_cache_test's sync-error-still-serves on 6.12

Status: merged `3b082c60` (main, `3ec7ca8a..3f1350dc`). M1.

Orchestrator's step (2026-10-24). Found by 24.2 on 6.12: `fault_cache_test` on
ext4 and btrfs fails its `sync-error-still-serves` case. When the cache disk
fails, `ls` gets `ECONNABORTED`, and the checking build logs
`invariant-checker: a check could not run` with
`INTERNAL: database disk image is malformed` (SQLITE_CORRUPT rather than EIO).
Classify it (dcfs bug, test assumption or kernel difference) and fix it before
24.2 merges; say whether newer kernels are affected too. *Test:* the failing
case on the 6.12 tier first. Fit: dcfs-protocol.

## 24.6 The umount helper's signal on 6.12

Status: merged `07120ea0` (inventory, 2026-10-24). M1.

Orchestrator's step (2026-10-24). Found by 24.2 on 6.12: `umount_helper.cc`
decides whether an unmount ended the superblock from `st_nlink == 0` on the held
fusectl connection directory. On 6.12 the entry vanishes after the last unmount
but its nlink stays nonzero, so the helper logs "is still mounted elsewhere ...
not waiting" and never waits for its daemon: `crashed_daemon_test` (3 cases),
`mount_dcfs_test` (`umount-helper-waits-for-the-daemon`, `-then-mount-at-once`,
`-last-copy-waits`, `-through-a-symlink-as-umount-fuse`) and xfstests
`generic/464` on ext4 ("Cache database ... in use by another dcfs process")
fail. Find a signal 6.12 does give, pin it in `kernel_facts_test` with its
kernel citation, and never fall back to timing. Fix before 24.2 merges. *Test:*
the failing cases on the 6.12 tier first. Fit: dcfs-implementer.

## 24.7 btrfs lookup-read-error on the minimum kernel

Open, M1 (inventory, 2026-10-24). Investigate the 6.12 btrfs
lookup-read-error failure, classify backing behaviour versus a dcfs defect
or a test assumption, and fix before 24.2 merges. Keep the failing guest
case first and compare natively; report whether newer kernels are affected.
Order: after 24.8, before 24.2's merge. Owner: dcfs-protocol.

## 24.8 Idle ext4 journal abort and the sync contract

Open, M1 (inventory, 2026-10-24). Prove the idle-ext4 journal-abort sync
behaviour exposed by 24.2, with native guest evidence and the formal model
before changing the protocol. Establish what sync success proves and what
must remain dirty after failure. Feed the result into 25.28f's directory
sync assumptions. Order: after 24.10, before 24.7 and 24.2's merge.
Owner: dcfs-protocol; deterministic failing tests first.

## 24.9 Extra root fsync only where the kernel needs it (done)

Merged dc26bdb2b, M1 (inventory, 2026-10-24). Restrict the extra backing-root
fsync to kernels without `150c174a6053`; do not impose that backing I/O on
kernels containing the fix. Verify the stable backports, not just the release
number, and pin both sides with kernel-facts/native guest tests before the
implementation. Preserve 24.4's shutdown/restart guarantee. Order: after 24.5,
before 24.11 and 24.2's merge. Owner: dcfs-protocol.

## 24.10 A backing probe in formal/ can fail without answering

Open, M1; formal side of F80 (25.143). russ, 2026-10-24:
"A failure to check whether a path exists does not mean that the path
does not exist ... I agree. Do it."

Audit backing probes in `formal/`: success, absence and error must be
distinct outcomes. An error supplies no answer and must not install an
absence or clear unknown state. First show a model counterexample for a
probe that currently conflates them, then fix the model and its configs;
check the matching code and deterministic fault tests. Order: after
24.11, before 24.8; coordinate 25.143's predicate audit. Owner:
dcfs-protocol.

## 24.11 Three bounded retry loops: model, then remove (done, 122318b8)

Merged 122318b8, M1; F81. russ, 2026-10-24: "Do it as a protocol step, find the
race, and fix it. Also, if there is a race, fix the model so it shows
the race too."

The loops in `dcfs/dir_cache_fs.cc` are RemoveChild, Rename and
ListCached (at `934aaf36`: lines 1266, 1400, 2413). Find each race
with a deterministic test; show it in `formal/` first. Fix by waiting
on the event or by a design in which the retry cannot happen: no retry,
timer or attempt budget. This absorbs 25.10a, including its liveness
property, atomicity expected-red retirement and enforcement work; do
not dispatch a second retry-loop job. Retain 12.16a's refinement work
without making this urgent bug chain wait for all of it. Order: after
24.9, before 24.10; fixes block 24.2. Owner: dcfs-protocol.

Correction (F818, 2026-11-18): 24.11 did not retire the atomicity
expected-red for readdir. RemoveChild and Rename no longer reply
`EAGAIN` (P6-S1), but ListCached still populates once and replies
`EAGAIN` when its listing cannot be recorded. F818 removes that
`EAGAIN`, by the merge russ agreed to on 2026-11-18 (docs/design.md, "A
listing beside a mutation in flight: the merge"): the model first, then
the code.
