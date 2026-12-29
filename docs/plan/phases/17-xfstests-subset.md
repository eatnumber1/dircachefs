# Phase 17 — xfstests subset

After Phase 15 (The `mount.dcfs` wrapper), which gives xfstests a mount helper:
`FSTYP=fuse`, `FUSE_SUBTYP=.dcfs`): run the generic tests
that apply, with per-filesystem expected-failure lists in the style of
pjdfstest's; triage every failure as a dcfs bug (test first, then fix) or
a documented limitation.
Owner: Sonnet. Order: after Phase 15 (The `mount.dcfs` wrapper), which gives xfstests a mount helper.

## 17.1 The generic group against dcfs (merged 2026-10-10, 5ea0719)

Built in lane-4 (eight commits; two Opus review rounds, then a rebase over
15.6b/15.8/15.9 and a merge without further review). As merged: an Alpine
tools repository (`@alpine_xfstests_tools`), about 125 helper programs
from xfstests' src/ built static from the pinned @xfstests, a two-hunk
guest patch (musl bash's echo and oom_score_adj; `_fs_type` reporting
`fuse.dcfs`), a musl-to-glibc strerror LD_PRELOAD shim (interim; 17.1b
replaces it), a Python rootfs builder (`mke2fs -d`), guest scripts with
per-backing expected-failure lists, per-backing notrun lists (about 572
entries each, with reasons) and an exclusion list of six, a 25-fixture
gate self-check run under the pinned busybox and gawk that fails on
unlisted or changed notruns and on listed timeouts, a `mount` wrapper
giving each FUSE mount its cache_db/suid/dev (no allow_other: 15.8 always
passes it), `check` in batches of ten under a 200 s per-test limit with a
blocking `read -t` watchdog, raw-device tests ending their batch (the
gate caught generic/740 mkfs'ing the scratch device under generic/770),
six shards per backing, 1024 MiB guests, `/cache` on tmpfs, daemon CPU
ticks per test in the results line, 18 of 18 shards green. The image's
`umount` wrapper went when 15.6b's `umount.fuse.dcfs` helper covered it,
and the mount retry went with 15.6b's mount-namespace fix. Results per
backing: 152 pass, 14 listed failures, about 572 not run (reflink,
dmsetup, godown, quota, fuse-sized mkfs). The 40 slow tests sit in a
manual `xfstests_slow_<fstype>` set (eight shards, 1500 s limit, lists
empty until 17.3). All xfstests targets are incompatible under asan/ubsan
(the shim's `__asan_report_load1` relocation failure measured; 17.1c).
A dedicated `xfstests` CI job runs one runner per backing (25-45 min of
tests, 70-90 with a cold build); test.sh's default selection excludes the
xfstests and manual tags, with a unit test. Two justified timers remain
in the guest scripts and are on the sleep allowlist. Findings: 17.2
(setgid), 17.3 (the slow set).

## 17.2 Setgid kept after an unprivileged write (bug, from 17.1)

generic/683-685: fallocate, punch and zero by a caller outside the file's
group leave S_ISGID set where the backing clears it; write(2) and
truncate have the same gap. Why (review): the kernel's VFS computes
ATTR_KILL_SGID with today's rule (`setattr_should_drop_sgid`: drop if
S_IXGRP, or the caller is neither in the group nor CAP_FSETID), but
`fuse_setattr` throws ATTR_KILL_* away because dcfs negotiates neither
HANDLE_KILLPRIV nor _V2 and re-derives with the pre-6.2 rule (S_ISUID
always, S_ISGID only with S_IXGRP); and dcfs's `FallocateFd`, `WriteFile`
(fallback) and `CopyFileRangeFd` run as root with CAP_FSETID, outside
`AsCaller` (only chown, truncate and utimes are inside it), so the
backing's own `file_remove_privs` keeps the bit too. Fix: run those three
inside `AsCaller` (a non-root fsuid drops CAP_FSETID; the backing applies
the current rule with the caller's fsgid and groups); no protocol or model
change (`BeginAttrChange` marks the record unknown, phase 3 reads the mode
back); a design.md note under "Caller credentials". Not HANDLE_KILLPRIV_V2
alone (the kernel then sends nothing for fallocate or passthrough writes).
Passthrough writes never reach dcfs, so the kernel's legacy rule decides:
either decline passthrough for writable opens of S_ISGID files, or the
one-line kernel fix (`fuse_setattr` calling `setattr_should_drop_sgid`
after refreshing i_mode), worth sending upstream alongside the FUSE
generation patch (russ sends). Tests first: harness
`FallocateByCallerOutsideGroupClearsSetgid` (forged uid/gid 1000 on a
root:root 02666 file; expect 0666 on the backing and in the cache) with
group-member and root controls, the same for Write and CopyFileRange;
guest `credentials.sh` checks for fallocate/punch/zero/write/
copy_file_range/truncate comparing against the same operation on a native
directory, rechecked after a cold cache; then 683-685 leave the lists.
Owner: dcfs-implementer (Opus review of the credentials change), after
17.1 merges and 23.11's code half lands (backing.cc).
Status 2026-10-11: done, merged bc010b9 (lane-2). As built: FallocateFd,
WriteFile (fallback) and CopyFileRangeFd run under AsCaller(req.Caller(), ...);
unit tests in dir_cache_fs_test.cc verify setgid dropped (02666 -> 0666) for
outside-group callers while root and group members retain it; guest
credentials.sh tests all write-family operations against native filesystem and
cold cache; generic/683-685 removed from expected failure lists.

## 17.2b Setgid through passthrough, and a non-owner's EPERM (from the 2026-10-16 review of 15.11; merged 2026-10-17, 1ed1280)

The review of Gemini's week found two suspected setgid bugs that 17.2's
tests do not reach. Reproduce each first (test failing on today's code,
quoted), then fix.

1. **Passthrough writes keep S_ISGID.** A caller outside the file's group
   writes a 06666 (or 02666 group-executable) file opened with FUSE
   passthrough: the write never reaches dcfs, and the kernel's FUSE path
   applies the pre-6.2 rule (`fuse_setattr` drops ATTR_KILL_SGID;
   notes/kernel-patches.md row 4), and passthrough I/O runs with the
   backing file's saved credentials (root, CAP_FSETID), so the backing's
   `file_remove_privs` keeps the bit too. The workaround-first rule
   applies: dcfs declines passthrough for a writable open of a file with
   S_ISGID (or S_ISUID) set, so such writes come through dcfs's own write
   path, which 17.2 already runs inside `AsCaller`; the kernel patch later
   retires the workaround (recorded in kernel-patches.md row 4). Measure
   the cost (a guest bench line for writes to a setgid file) and say it in
   design.md.
2. **A non-owner's write to a world-writable setgid file fails EPERM**
   through dcfs where the native filesystem allows it and clears the bit.
   Find the cause (likely a mode change dcfs issues on the caller's behalf
   that only the owner may make) and fix it so dcfs answers what the
   backing answers.

Tests: harness tests for both with forged credentials (outside group,
group member and root controls), and guest `credentials.sh` checks against
the same operations on a native directory, warm and after a cold cache;
xfstests lists updated only if a listed test changes outcome. No protocol
change is expected (`BeginAttrChange` already marks the record unknown);
if one appears, the model changes in the same step. Protocol agent.

## 17.2c Passthrough writes cost a round trip each (lead, from the 2026-10-17 review of 17.2b; done 2026-10-17, 4fb95db: V2 recommended, adopted as 17.2e)

17.2b's `dcfs_bench` `Write` case measured 9.1 ms per MiB through
passthrough against 0.14 ms on the backing (ext4 guest, 1 MiB in 64 KiB
writes, mean of 5). The reviewer's guess, unconfirmed: without
`HANDLE_KILLPRIV_V2` FUSE clears `SB_NOSEC` (fs/fuse/inode.c:1622), so
`backing_file_write_iter` calls `file_remove_privs` on every write
(fs/backing-file.c:266), costing a `GETXATTR security.capability` round
trip each. First count requests by type during `BM_Write`; if WRITE
requests appear, passthrough is not engaged at all. Then decide with
russ whether negotiating `HANDLE_KILLPRIV_V2` (and taking over privilege
removal) is worth it. dcfs-investigator.

## 17.2d Supplementary groups for credential-overriding callers (lead, from the same review)

`FuseRequest::Caller` (`dcfs/fuse_request.cc`) reads supplementary
groups from `/proc/<pid>/status`, which shows a task's real (objective)
credentials, while the request header's uid and gid are subjective. For
kernel callers that override credentials (nfsd once dcfs is exported,
ksmbd, overlayfs) the groups can be wrong. Confirm with a test (nfsd in
the guest exporting a dcfs mount), then decide the fix. Before dcfs is
NFS-exported in earnest. The same root cause, the request not carrying
the caller's full credentials, leaves one 17.2b edge: a uid 0 caller
without CAP_FSETID writing a setgid file outside its group keeps setgid
through dcfs where the backing clears it. The uid-0-without-CAP_FSETID
edge is closed for writes, fallocate, copy_file_range and truncate (the
*-nofsetid-* cases, 17.2e round 4); the chown case, sgid-nofsetid-chown
(native 0:666, mount 0:2666), is closed by F1047. dcfs-protocol.

## 17.2e Negotiate HANDLE_KILLPRIV_V2 (russ, 2026-10-17: "LGTM to adopting killpriv_v2"; merged 2026-10-18 26bf55c1: killpriv V2 with the kernel's FUSE verdict obeyed for truncate both ways, one removal for fallocate and copy_file_range, /proc only after file capabilities go, startup refusal without CAP_FSETID or outside the init user namespace, CapabilitySet, caller_capabilities_test, kernel_facts cases for every relied-on kernel behaviour)

17.2c's option A (`docs/plan/notes/passthrough-write-cost-17.2c.md`,
section 4A, which is the brief's detail). dcfs sets
`FUSE_CAP_HANDLE_KILLPRIV_V2` in `DirCacheFS::Init` and takes over
privilege removal: the kernel then keeps `SB_NOSEC` and stops sending a
`GETXATTR security.capability` before every passthrough write.

- **Failing first:** the six `setuid-*` cases in `guest/credentials.sh`
  pass today and fail with V2 alone (a non-owner's passthrough write keeps
  setuid). Show that, then fix.
- **The rule:** the empty SETATTR (and `FATTR_KILL_SUIDGID`, which libfuse
  hands over as `FUSE_SET_ATTR_KILL_SUID`) clears setuid as well as setgid
  wherever a write by the caller would: any caller without `CAP_FSETID`
  (`DirCacheFS::Setattr`, `backing::SetAttrFd`, `WriteClearsSetgid`
  generalised). Handle `FUSE_WRITE_KILL_SUIDGID` on non-passthrough writes
  and `FUSE_OPEN_KILL_SUIDGID` on an `O_TRUNC` open, each with a test.
  The uid-0-without-CAP_FSETID limitation stays 17.2d's.
- **Retire what V2 makes dead,** each removal shown by the tests still
  passing: the 06666 passthrough decline in `PassthroughFor`, and
  `RequestedMode`'s truncate bullet if the truncate now arrives as
  `FATTR_KILL_SUIDGID`. Also `security.capability` must go on a write as
  the kernel would drop it; test it.
- **No V2, no passthrough:** V2 is protocol 7.33, passthrough 7.40, so
  require V2 wherever dcfs takes passthrough and keep one path; say what
  happens on a kernel without it (and test the refusal or fallback).
- **Measure:** `//test/qemu:bench_write_test` request counts (GETXATTR per
  write gone) and `dcfs_bench` `Write`/`SetidWrite` before and after; the
  README performance table updated.
- **Docs:** `docs/design.md` "Caller credentials", README,
  `docs/plan/notes/kernel-patches.md` row 4. No model change is expected
  (a setattr's phases do not change); say so in the report if that holds.

Owner: dcfs-protocol, then an Opus review (identity and permissions).

As built (lane-3, branch step-17.2e, rebased 2026-10-18 onto 333998c9).
Rounds 1 and 2: `DirCacheFS::Init` requires V2 beside POSIX ACLs and
DONT_MASK (`InitWithoutHandleKillprivV2IsRefused`); every file gets
passthrough (`PassthroughFor`, `MakeBackingFile`'s mode and
`RequestedMode` retired); the empty SETATTR on a file open for writing is
the write's removal (17.2b's `KILL_SGID` marker became
`FUSE_SET_ATTR_KILL_PRIV`); groups come from `/proc/<tid>/task/<tid>/status`
(`dcfs/proc_status.h`, replacing `fuse_req_getgroups`), with one
read-to-EOF helper (`dcfs/proc_file.h`). Round 3 (russ: "what is the
behavior when dcfs is not in the loop? I want that behavior"): the kernel
sends a write's empty SETATTR only for a writer without `CAP_FSETID` or
after removing `security.capability`, so dcfs clears by
`SuidgidClearedByWrite` with no `/proc` read unless a REMOVEXATTR of the
capability came right before (`BackingFile::capability_removed`); only then
does `FuseRequest::CallerHasCapFsetid` ask `/proc` (CapEff for the
request's uid, `ns/user` against dcfs's), and the bits stay where it
vouches. Round 4 (review findings F1-F6 and nits, 2026-10-18):
`AsCallerKeepingCapFsetid` (AsCaller, then `capset` raises `CAP_FSETID`
from the permitted set; `syscalls::capget`/`capset`) runs the backing
truncate, fallocate, copy_file_range and fallback write, so the kernel's
decision on the FUSE side is the only removal; a truncate obeys
`FATTR_KILL_SUIDGID` both ways whatever the uid (the uid 0 case is gone;
no chmod where no setid bit is set; the KILL_PRIV chmod no longer marks
the access ACL unknown, since it leaves the ACL as it was); `FuseRequest`
reads the status file once per request (`CallerStatus`); `mount.dcfs`
refuses a child user namespace (`RequireInitUserNamespace`); `testutil
runascap` runs bob with an ambient `CAP_FSETID` (`credentials.sh`'s
`*-fsetid-*`). Pinned prices: `setuid-root-capchownheld` (native 0:666,
mount 0:4666, the unsafe direction: root's `chown(path, -1, -1)` of a
held file with `security.capability` is a REMOVEXATTR and an empty
SETATTR, as that holder's write), `capchown-other-strips-then-fails` (a
non-owner's chown strips the capability, then `EPERM`), and
`sgid-fsetid-chown` (native 0:2666, mount 1:2666). Decision with an
alternative: the truncate keeps the caller's fsuid with `CAP_FSETID`
rather than running as root (the review's suggestion), one mechanism with
fallocate's. No model change: a setattr's phases are unchanged. Coverage
baseline: main's (97.27 / 83.97).

Round 5 (a fresh agent, the round 4 findings, 2026-10-18): `capget` is
fallible again (`security_capget`), its failure covered by
`backing_fault_test`'s `--wrap=capget`; `mount.dcfs` refuses a daemon
without `CAP_FSETID` in its permitted set (`backing::RequireCapFsetid`);
capability masks are a `CapabilitySet` (`dcfs/capability_set.h`); pid 0
is `std::nullopt` in `FuseRequest` (no `/proc` lookup), and
`CallerStatus` is `CallerProcCredentials`; `ParseProcStatus` refuses with
`InvalidArgument`; `proc_file_test`. The blocks 17.2e had added to
`credentials.sh` that mount on their own moved to
`caller_capabilities_test` (`syscalls::prctl<PR_CAPBSET_DROP>`,
`syscalls::unshare`), which also pins the refusal and the new price: a
caller holding `CAP_FSETID` only in a user namespace that maps the file
loses setgid through dcfs where native keeps it (native 2666, mount 666).
`kernel_facts_test` pins the kernel rules the step relies on. Declined:
`NS_GET_PARENT` for the init namespace check (it fails with `EPERM` in
every user namespace, pinned). Long comments point to design.md. Coverage
not measured this round (quota).

## 17.2f Setuid and setgid, every case, against native (russ, 2026-10-17: "Yes"; after 17.2e)

russ asked whether 17.2e's review showed completeness, not only
soundness. It did not: credentials.sh is a hand-picked 233 checks. This
step makes the space explicit and checks all of it differentially.

- **The cross product:** operations (passthrough write, fallback write,
  fallocate, copy_file_range, truncate, O_TRUNC open, chown/chgrp
  including -1,-1, a shared-mapping write) x callers (owner, non-owner in
  and out of the group, root with and without CAP_FSETID, a user-
  namespaced root) x file states (setuid, setgid with and without group
  execute, both, neither; with and without security.capability) x (held
  open for writing or not) x (cache warm or cold), on ext4, xfs and btrfs.
- **Native is the oracle:** each case runs on the backing directly and
  through dcfs; mode, owner and xattrs must match. No hand-written
  expectations.
- **Known divergences are a table** (case pattern, reason, russ's
  approval where it is a price); any other difference fails.
- **The callers that need setup** (nfsd exporting the mount, overlayfs
  over it, an io_uring writer) are small dedicated sets in the same
  framework.
- In C++ on 25.34's helpers (the no-new-shell rule), replacing
  credentials.sh, every one of its current checks kept.

Owner: dcfs-implementer (medium), then a review against the kernel's rules.

**Split into reviewed slices (backlog order, russ, 2026-10-19: "Yes I approve
proposal 2 as a whole."; `process.md` `rule-reviewed-slices`).** By operation
family in the cross product (the list in this section).

## 17.2g CAP_SYS_RESOURCE reaches every caller through passthrough (found by 17.2e's round-3 review, 2026-10-18; queued, not started)

Passthrough writes run with the daemon's CAP_SYS_RESOURCE: the backing file
is opened with the daemon's credentials (fs/fuse/backing.c:122), and
AsCaller keeps CAP_SYS_RESOURCE too. ext4's root-reserved blocks
(fs/ext4/balloc.c:654-657, Linux v7.3-rc7) are therefore open to every
caller through dcfs, where a native non-root caller gets ENOSPC.

- **First, a native differential test** (behave like the backing): a
  non-root caller writing into the reserved blocks on ext4, natively and
  through dcfs, with the same results required; then the same on xfs and
  btrfs where they reserve blocks.
- **Then a design.** capset is out for passthrough. Options to weigh: open
  the backing file with the caller's credentials; or drop CAP_SYS_RESOURCE
  from the daemon's effective set before BACKING_OPEN. The step decides and
  cites the kernel code path it relies on.
- Owner: dcfs-protocol (the credentials and identity boundary), after 17.2e
  and 17.2f merge.

## 17.3 Performance finding (done 2026-10-11, 313bff6)

29 metadata-heavy tests run 20-50x slower through dcfs (4-37 s natively,
200 s or more through dcfs), the daemon CPU-bound in the stall reports,
one test in a SQLite fsync until /cache moved to tmpfs (the per-create
fsync that 23.11 removes); host load 14-30 on 4 cores confounds it. First
a remeasure on a quiet host with the daemon's CPU seconds per test
(17.1's results line), then the `xfstests_slow` set's numbers after
23.11; the tmpfs cache understates production on an SSD (WAL fsync cost):
say so in the note. Owner: dcfs-investigator.
Status 2026-10-11: done, merged 313bff6. Full report in `docs/plan/notes/slowness-17.3.md`.
Measured side-by-side with `xfstests_costs.py`: daemon CPU accounts for 80-98%
of extra latency (single-threaded CPU bound at 100% of a core). Waiting/IO accounts
for only 2-20%; extra disk flushes are negligible (-4 to +21). Conclusion: the
slowness is an architectural design bottleneck (single-threaded FUSE event loop,
per-op SQLite transactions, 3-phase write-through protocol), not parameter tuning.
`test/qemu/guest/xfstests.slow` notes updated; `xfstests_dev_native_test_<fstype>`
added in `test/qemu/BUILD.bazel`.

## 17.4 Spike: In-daemon CPU breakdown under serial metadata storms (russ, 2026-10-11)

Dropped (russ, 2026-12-28: "drop these"). Row F1633 profiles the same cost.

Step 17.3 proved that in-guest daemon CPU accounts for 80%–98% of the latency
difference between dcfs and native ext4 under metadata storms.
This spike profiles the daemon during a representative serial metadata storm
(e.g., `generic/007`'s 100k creates/unlinks or `generic/471`'s 10k creates)
to determine the exact fine-grained breakdown of daemon CPU consumption:
1. Instrument or sample the daemon using `perf` / Linux sampling / symbol-level
   profiling in the guest under the serial workload.
2. Attribute the ~312 µs/op daemon CPU budget into:
   - FUSE message handling: read/write on `/dev/fuse`, context switches, libfuse framing.
   - SQLite internals: statement preparation, B-tree traversal/balancing, pager, locks, WAL framing.
   - Backing filesystem interaction: `AsCaller` credentials switching (setfsuid/setfsgid/setgroups),
     `statx`, `openat`, `unlinkat`.
   - C++ runtime & bookkeeping: allocations, invariant checking/observers, hash table lookups.
3. Deliver report with flamegraph and symbol attribution table in `notes/metadata-storm-breakdown-17.4.md`.
Scheduled soon; owner: dcfs-investigator.

## 17.1b A glibc rootfs for xfstests (from the review; after 17.1, not instead)

Base the xfstests root on third_party/debian's rules_distroless snapshot
rootfs (the NFS test's chroot machinery: pinned snapshot.debian.org,
debs.lock, the ownership and rootfs-invariant gates), trixie so xfs_io is
new enough, not on 15.6's systemd image (xfstests needs no systemd). Gate,
lists, wrappers and guest scripts carry over; the image builder and the
package set change. Removes the strerror shim, the echo hunk, the musl
getopt artefacts (680, 749), the multi-call coreutils problem (452),
probably 478, and the image's ownership/mtime reproducibility problem;
adds libaio, liburing and libhandle (about 26 aio-dio and io_uring tests
that matter for O_DIRECT and AIO through FUSE), dbench and python3.
Owner: dcfs-implementer.

## 17.1c A sanitizer subset (from the review)

A curated set of plain-passing generic tests that finish natively in about
30 s, run under asan and ubsan in the weekly job: `asan_mem` measured with
reclaim_scans = 0, a scaled per-test limit, the helpers with
`fully_static_link` plus `-fno-sanitize=all` in their linkopts, the shim
(while it exists) with `-fno-sanitize=all`. Owner: dcfs-implementer, after
17.1b if it lands first (simpler without the shim).

Also from the review, later: the rootfs image reproducible across machines
(a sorted tar with uid 0 and a fixed mtime into `mke2fs -d`, or the
Debian builder's ownership gate); a one-hunk patch so `_scratch_mkfs` for
FSTYP=fuse runs a per-test hook (fresh mkfs and database), removing the
batch-sharing dependence; one shard per backing with `checked_dcfs`; a
tree digest of TEST_DIR through dcfs versus native at the end of each
shard.

## 17.5 Tests ported from the OpenZFS suite's ideas (russ, 2026-10-17; queued, M2)

We adopt nothing from ZTS as a suite: it needs a ZFS pool throughout and
ksh93. CDDL is file-level copyleft and binds only the covered files, so
using it in tests would be fine, but russ chose (2026-10-17): "write our
own similar ones, using our own style rules, only for tests that don't
overlap ones we already have (whether that's our own homegrown tests,
xfstests, or pjdfstests)". So each item below is first checked against
our guest tests, xfstests and pjdfstest; only uncovered ones are written,
as C++ guest tests in our style that compare dcfs with the backing (dcfs
must behave like the backing), citing the ZFS file that inspired them.
No CDDL code is copied.
Survey: notes/zfs-test-suite-survey-2026-10-17.md.

Iteration counts, not sleeps or time-bounded loops (load-agnostic).
Before each item, check existing coverage: xfstests readdir-while-renames
and t_truncate_cmtime; our rename.sh, setattr.sh, atime.sh and stress.sh.

Ordered items (audited 2026-12-29 against guest tests, unit tests,
xfstests, pjdfstest, `formal/` models and `tools/{kernel,parser}_proof/`
proofs; row F4115):

1. **Remains.** `nlink` under a rename, unlink and open race (ZFS
   `tests/zfs-tests/cmd/rm_lnkcnt_zero_file.c`, `link_count_001.ksh`).
   `formal/gone_rows.tla` is sequential; `formal/dcfs.tla` and
   `formal/kcache.tla` omit child `nlink`;
   `harness_{rename,remove_child,create,open_file,getattr}.cc` and
   `harness_name_calls.cc` are single-threaded. `rename_test.cc`, `rename_diff_test.cc`,
   `removed_test.cc`, xfstests `generic/002` and `generic/035` are
   sequential; `rename_observer_test.cc` races `RENAME_EXCHANGE` without
   unlink, `O_CREAT` or `st_nlink` checks; `generic/084` races
   `ln -f`/`rm -f` against `open`, not rename/unlink/open-create with
   `st_nlink` checks; `stress_test.cc` checks only the final tree.
2. **Remains.** Two processes renaming nested directories into each other
   (`cmd/rename_dir.c`, `rename_dirs_001_pos.ksh`). `formal/dcfs.tla` has
   at most two sibling directories; `harness_rename.cc`
   (`harness_name_steps.cc`) explicitly excludes renaming one of the two
   directories or onto one and is single-threaded; `rename_diff_test.cc`
   (`EINVAL_ancestor`, `dir_across_parents`) is single-threaded;
   `rename_observer_test.cc` swaps files in one directory; xfstests
   `generic/631` tests overlayfs whiteout deadlock and `generic/736`
   tests `readdir-while-renames` in one directory.
3. **Remains.** Concurrent `O_APPEND` from threads with an exact final
   size (`cmd/threadsappend.c`). `harness_io_calls.cc` and
   `harness_io_change.cc` prove a single write with no concurrent file
   changes; `write_test.cc`, `per_open_flags_test.cc`,
   `sparse_copy_declined_test.cc` and `dir_cache_fs_open_test.cc` are
   single-threaded; xfstests `generic/069` (`src/append_writer.c`) gives
   each process its own `testfile.<pid>`; `generic/464` does not check
   final size; `generic/586` races one AIO DIO append against `fallocate`.
4. **Partially covered; remains narrowed to `fallocate` extend vs
   `FALLOC_FL_KEEP_SIZE` timestamps and plain `write(2)` `mtime`/`ctime`
   against the backing** (`cmd/ctime.c`, `truncate_timestamps.ksh`,
   `fallocate_extend_timestamps.ksh`). Struck rows:
   - `read` `atime`: `atime_test.cc`, `dir_cache_fs_times_test.cc`,
     `formal/dcfs_atime.tla` (`FileExact`).
   - `creat`: pjdfstest `tests/open/00.t` (file and parent times),
     `harness_create.cc`.
   - `utime`/`utimensat`, `chmod`, `chown`, `truncate`/`ftruncate`:
     proved by `harness_attribute_calls.cc` +
     `harness_attribute_change.cc` + `harness_setattr.cc`; tested by
     `setattr_test.cc`, `per_open_flags_test.cc` (`SizesSetAgain`,
     `EmptyAndOpen`), xfstests `generic/221` and `generic/313`
     (`t_truncate_cmtime`), pjdfstest
     `tests/{chmod,chown,truncate,ftruncate,utimensat}/00.t`.
   - `link`: proved by `harness_link.cc`; tested by xfstests
     `generic/236` and pjdfstest `tests/link/00.t`.
   - `setxattr`: proved by `harness_xattr_request.cc`; tested by xfstests
     `generic/728` (and `generic/307`).
   - Remaining: `harness_space_calls.cc` explicitly excludes times;
     `write_test.cc` (`Fallocate`), xfstests `generic/315`, `generic/420`
     and `generic/468` do not check that `FALLOC_FL_KEEP_SIZE` leaves
     `mtime`/`ctime` unchanged; pjdfstest `posix_fallocate/00.t` has no
     `FALLOC_FL_KEEP_SIZE`; existing `write` time checks cover mmap
     (`write_test.cc`, `generic/080`, `generic/215`) and
     `copy_file_range` (`copy_test.cc`), not plain `write(2)`.

Then, medium:

5. **Remains.** `mmap` against truncate races (`mmap_ftruncate.c`,
   `mmap_read_truncate.c`). `formal/dcfs_atime.tla` (`MC_atime_mapping*`)
   and `formal/kcache.tla` model attribute/capability invalidation, not
   page-fault vs `ftruncate` races; `kernel_proof`/`parser_proof`
   exclude the page cache and concurrency; `kernel_facts_mapping_test.cc`,
   `write_test.cc`, `stress_test.cc` (`fsx`) and xfstests
   `generic/{029,030,469,749}` are single-process sequential;
   `generic/095` has no `ftruncate` racing mmap faults.
6. **Partially covered; remains narrowed to N files x M xattrs up to
   64 KiB verified after `drop_caches` and restart, plus non-root
   `getxattr` denial on a mode-000 file** (`cmd/xattrtest.c`,
   `xattr_003_neg.ksh`). Struck parts:
   - Single-file 64 KiB value limit (and `E2BIG` at 64 KiB + 1):
     `xattr_limits_test.cc` (ext4, xfs) and xfstests `generic/486`.
   - Non-root `setxattr` denial: proved by `harness_xattr_calls.cc` +
     `harness_xattr_{steps,change,request}.cc`; tested by
     `xattr_errors_test.cc` (`ASetxattrOfOneWhoIsNotTheOwnerFailsAsNatively`)
     and `credentials_test.cc` (`AUserXattrNeedsWritePermission`).
   - Remaining: multi-file x multi-xattr scale verified across
     `drop_caches` and restart (`xattr_limits_test.cc` is one file and
     one xattr and skips btrfs; xfstests `generic/642` is `[SLOW]`
     `fsstress` up to 10 KiB without post-restart value checks;
     `harness_xattr_*` bound names and values small), and non-root
     `getxattr` on a mode-000 file (`harness_xattr_calls.cc` leaves
     `inode_permission` abstract and no guest test checks it).
7. **Partially covered; narrowed.** `O_TMPFILE`: `O_EXCL` cannot be
   linked; the mode honours the umask (`tmpfile_001..003`,
   `tmpfile_stat_mode.c`).
   - *Covered:* `O_TMPFILE | O_EXCL` unlinkable, `linkat` via
     `AT_EMPTY_PATH` and `/proc/self/fd`, `readdir` visibility and stats
     matching the backing (`test/qemu/guest/copy_test.cc`
     `CopyTest.AnUnnamedFileIsNamedAsTheFilesystemNamesIt`,
     `test/qemu/guest/removed_test.cc`
     `RemovedTest.ALinkedClosedTmpfileAnswersAsTheBackingDoes`, xfstests
     `generic/004` and `generic/389`); mode honouring `umask`, tested
     with one umask (`0777 & ~027`) through `FUSE_TMPFILE` wire decoding
     in `dcfs/dir_cache_fs_open_test.cc`
     (`DirCacheFSTest.TmpfileAndCreateRepliesCarryTheirOpenPart`).
   - *Remains:* xattrs on an unnamed `O_TMPFILE` file, compared with the
     backing (`tmpfile_001` sets and reads an xattr on the unnamed file;
     `tools/parser_proof/proof_only/harness_tmpfile_row.cc` excludes
     objects with xattrs, and `test/qemu/guest/removed_test.cc` exercises
     xattrs only on an unlinked named file).
8. **Remains.** Concurrent `copy_file_range` with `SEEK_DATA` and
   `SEEK_HOLE` (`tests/functional/cp_files/seekflood.c`, MIT).
   `harness_space_calls.cc`, `harness_space_change.cc`,
   `harness_change_data.cc` and `harness_ask_data.cc` are
   single-threaded; `copy_test.cc`, `sparse_copy_test.cc`,
   `sparse_copy_declined_test.cc` and xfstests
   `generic/{285,286,430..434,436,445,490,539,553,564,565,706}` are
   single-threaded.

Remaining after the 2026-12-29 audit: items 1, 2, 3, 4 (narrowed), 5,
6 (narrowed), 7 (narrowed), and 8.

## 17.6 Tests that pin what the kernel and dcfs do for O_DIRECT and inotify (russ, 2026-10-18: "add tests demonstrating that fact. That way we notice if it ever changes"; dispatched 2026-10-18, lane 4)

Merge record (clerk batch 12, 2026-10-18): merged as db922fd8 after one
style-review fix round (all 16 findings addressed; Q1-Q3 decided by the
orchestrator; ChangeTree returns a Status instead of ASSERT_NO_FATAL_FAILURE,
accepted). Evidence: kernel_facts_test_{ext4,xfs,btrfs} pass (8.5 / 11.1 /
14.5 s); syscalls_test passes with the nine new wrappers (mmap, munmap,
mincore, statfs, inotify_init1, inotify_add_watch, chmod, rename, rmdir);
//tools/... 50/50; four mutations rechecked to fail. Finding: btrfs falls
back to buffered I/O for misaligned O_DIRECT (fs/btrfs/direct-io.c:940-943,
v7.3-rc7) where ext4 and xfs return EINVAL; dcfs matches each.

Explore research, 2026-10-18, under "behave like the backing": these are
facts today, and the tests pin them so a change shows up.

- O_DIRECT through passthrough behaves like the backing and is really
  direct (fs/fuse/passthrough.c:169-171 opens the backing file with the
  caller's f_flags, v7.3-rc7). Compared with native, on each filesystem
  the guest runs.
- `fcntl(F_SETFL, O_DIRECT)` on a passthrough FUSE file does not reach its
  backing file (fs/fcntl.c:37; fs/backing-file.c:95-100, 164-174): a kernel
  quirk, pinned. Recorded as a candidate in docs/plan/notes/kernel-patches.md.
- inotify on the mount sees changes made through the mount.
- A passthrough write raises IN_MODIFY on both inodes (the mount's and the
  backing's).
- A change made on the backing raises nothing on the mount: the
  exclusive-access limitation in README.md, pinned.

Ordered and load-agnostic: each verdict counts events, with no sleeps;
time appears only as a hang guard.

Owner: dcfs-implementer, lane 4.

Ruling (russ, 2026-10-18: "technically we don't need them. I like having the
proof that it works though"): the kernel-facts pins test the kernel, not dcfs.
`kernel_facts_test` runs only in the weekly workflow, never in fast, presubmit
or per-push CI. That moves in 25.34's rebase if it is small, else as a
follow-up.

## 17.6b Pin fanotify and dnotify behaviour on the mount (russ, 2026-10-18: "what about fsnotify?"; after 17.6)

17.6 covered only inotify. This step pins the rest of fsnotify, native
against the mount, each claim cited (path:line, Linux v7.3-rc7). Unsupported
cases are pinned as they are, not fixed.

1. fanotify permission events (FAN_OPEN_PERM, FAN_ACCESS_PERM) on the mount.
   A permission watcher on the backing does not see passthrough I/O: backing
   files carry FMODE_NONOTIFY_PERM (fs/file_table.c:208).
2. FAN_REPORT_FID and FAN_MARK_FILESYSTEM on a dcfs mount: does it work, and
   whose handles are reported (the FUSE export operations decide this).
3. FAN_MARK_MOUNT on the mount against the same mark on the backing.
4. dnotify F_NOTIFY, one case.

- Extends `kernel_facts_test` (C++ on the syscall wrappers): add
  `fanotify_init` and `fanotify_mark` wrappers. Each verdict counts events,
  with no sleeps; time appears only as a hang guard.
- Each case runs natively and on the mount, and the difference is the pin.

Owner: Gemini Flash via foreman when its pool allows, else dcfs-implementer.
After 25.34 merges, if the glue moves to `qemu_cc_test`.

Ruling (russ, 2026-10-18): the 17.6b pins join `kernel_facts_test` in the
weekly workflow only, never in fast, presubmit or per-push CI (see 17.6).
