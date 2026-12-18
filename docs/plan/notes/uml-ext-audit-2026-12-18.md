# Audit: guest tests that would improve under UML `time_travel = "ext"`

Asked by russ 2026-12-18 ("can you start an audit for all tests that can be
improved by making them use UML time travel with ext disks?"). Researched by
a dcfs-investigator worker of the Mechanization session; not fact-checked.
Read-only: nothing was built or run. The tree read was main at a35e0e401;
paths are relative to it. "READ" means read in the source; "INFER" means
reasoned from what was read; "NOT CHECKED" means not looked at or not
decided. Row F1598 tracks the moves.

## 0. What ext gives and what it does not (READ)

- Ext fixes disk waits in virtual time (a request costs its kind's latency in
  whole 256 ns steps), seeds the guest's randomness and serves up to three
  disks, the rootfs counting as one (`test/qemu/README.md:3144-3276`;
  `test/qemu/uml_verdict.h:121` `kUmlExtMaxDisks = 3`). A time-travel target
  has no QEMU target: `time_travel_refusal` / `qemu_test_targets`
  (`test/qemu/refusals.bzl:332-357`). So "moving" a test replaces its KVM run
  unless it is declared again under a new name, as
  `xfstests_ext_generic_192_test_*` is (`test/qemu/BUILD.bazel:6379-6385`).
- Ext does not touch emulator cost. 95% of guest test time was the emulator
  computing (`docs/plan/notes/test-times-2026-12-12.md`, "Audit" section:
  38,447 s
  wall, 36,692 s host CPU over 367 logs). The waiting that time travel can
  remove was about 2,100 s of 44,344 s, 5%, with `idle_long_test` (600 s) the
  largest piece and already done. What is left in that table is about
  1,450 s (my sum of its other rows, 12-12 numbers, TCG). Speedups on
  CPU-bound tests come from running on UML at all (no TCG), not from ext.
  Whether UML is faster than TCG for these workloads: NOT CHECKED (no
  UML-versus-TCG
  timing is in the notes or BUILD comments I read, apart from `idle_long`).
- A busy loop never lets ext's clock advance (`test/qemu/README.md`, the
  `time_travel_iowait_test` paragraph; `docs/plan/followups/F1540.tsv`, "hung 58
  minutes"). Consequences (INFER): a guest-side `timeout N` or a
  `clock_gettime` bound never fires on CPU time under ext, and a measured
  duration under ext is disk latency plus timers, not CPU. Good for
  determinism; wrong for any test that measures CPU or wall cost.
- Settle sleeps (INFER, the main reason ext beats plain time travel for shell
  tests). `tools/repo_shape_sleeps.txt:9-32` lists the bare sleeps that are "a
  settle with no event" (cancel.sh, cancel_inventory.sh, fault_backing.sh,
  fault_power.sh, fault_recover.sh, fault_selftest.sh, fault_shutdown.sh,
  memory.sh, nfs.sh, release_leak.sh, rename.sh). On QEMU each is a guess that a
  slow host can lose. Under ext the guest jumps to the timer only when it is
  idle and its disk requests have their fixed latencies, so the guess is
  "after everything runnable and every disk request has finished": exact.
  Plain time travel cannot promise that (the README says the clock may jump
  while host I/O is outstanding).
- UML limits that decide every row (READ): `uml_refusal` (cpus > 1,
  flight_check,
  kill_on, rootfs, env, flight_recorder, cost_attribution;
  `refusals.bzl:213-251`);
  `uml_qemu_test_refusal` for shell tests (cpus > 1, `needs`, kernel_failure,
  power_cut, boots > 1, ram_disks, systemd_image, read_attribution, a quote in
  cmdline, SCSI disks; `refusals.bzl:522-560`); `shard_count` refused under
  uml (`refusals.bzl:278-299`); `kernel` other than the default refused
  (`refusals.bzl:301-313`); needs UML does not provide: smp, kvm, kprobes, scsi,
  virtio_devices, systemd_image, stable_timing, thp
  (`test/qemu/uml_provides.txt:1-12`),
  and also (absent from the list, so refused) `real_time`, `second_cpu`,
  `proc_children`, `cachestat`, `fail_alloc`, `rseq`, `virtio_disk_names`.
  Note `virtio_disk_names` is the QEMU/UML naming problem (vdX vs ubdX,
  `test_needs.txt:80-88`); under ext the guest's disks are vdX
  (`README.md:3184-3188`), so INFER the need could be provided there; NOT
  CHECKED
  whether anything else in those tests (kernel_facts: kprobes too) blocks it.

What changed since the earlier notes:

- `idle_long_test` now runs under ext (`BUILD.bazel:4594-4608`; F1540 landed
  e42b2872e).
- `cancel_test` no longer has a `real_time` row (`test_needs.txt:198-199`: only
  io_counters and module_dm_delay), though `test-times-2026-12-12.md` listed it
  among the nine. The eight `real_time` rows left are `fault_freeze_test_*`,
  `fault_recover_test_*`, `fault_recover_btrfs_unpinned_test`,
  `fault_selftest_test` (`test_needs.txt:303-362`). NOT CHECKED when or why
  cancel's row went.
- pynfs is now four shards (`BUILD.bazel:3905-3948`) and the runner starts knfsd
  with grace 10 s and lease 30 s (`third_party/pynfs/pynfs_runner.cc:90-98`);
  `nfs.sh` did the same (`guest/nfs.sh:335-341`: 180 of nfs_test's 218 s were
  the 90 s defaults). So some of the 12-12 waiting in the NFS tests is already
  engineered out at the price of non-production lease and grace times.
- `sqlite_durability` is being replaced by deterministic cut targets
  (`docs/plan/notes/deterministic-sqlite-durability-2026-12-16.md`, Summary 5;
  F1540 "Then:" list). Not a new candidate.
- The 12-16 table has no guest test over 5 minutes except
  `sqlite_durability_test{,_ext4}` (346 s) and `xfstests_generic_551_test_ext4`
  (315 s) (`test-times-2026-12-12.md`, 2026-12-16 table). None of them is a
  waiting test.

## 1. Candidates, ranked (benefit against effort, best first)

Wall numbers are the 2026-12-12 TCG numbers of the notes unless stated; they
predate sharding and the grace cuts, so treat them as upper bounds.

### 1. The dm-delay trio (3 targets)

`cancel_test`, `cancel_inventory_test` and `mount_dcfs_test`.

All three are shell tests (`qemu_test`), 1 or 2 disks, need only `dm_delay`
(and `io_counters` for cancel_test), all provided
(`uml_provides.txt:21,16`; `test_needs.txt:198-199,480`).

- `cancel_inventory_test` (`BUILD.bazel:5380-5389`): it prints
  `inventory: NAME MS ms` and "the verdict is only that every step ran: VM
  timing is too noisy to pass or fail on" (`guest/cancel_inventory.sh:3-10`).
  This is the clearest reported-not-asserted case in the suite. Under ext each
  line is a function of the delay target (DELAY_MS 10, line 22) and the disk
  latencies, so the numbers can become assertions (a request path that waits
  twice as long is a regression). It also has a settle sleep for RELEASEs
  (`cancel_inventory.sh:160`, listed in `repo_shape_sleeps.txt:13`).
- `cancel_test` (`BUILD.bazel:5360-5372`): "returns within 2 s (8 s under TCG)"
  is a time-bound verdict; `timeout -s INT 1 ls` then "ls finished within 1 s"
  and "reads of the delay device under a quarter of the full listing"
  (`guest/cancel.sh:61-68,108-122`). Under ext the read count in one virtual
  second is a constant, so the TCG margin goes. `sleep 1` at line 139 is a
  settle (`repo_shape_sleeps.txt:12`).
- `mount_dcfs_test` (`BUILD.bazel:3627-3634`): a dm-delay of 2000 ms makes the
  daemon slow to exit (`guest/mount_dcfs.sh:527-533,589,607-612,685-693`) and
  asserts `elapsed -ge 1000` ms of uptime. The 12-12 audit gives 40 s of 87 s as
  waiting (`test-times-2026-12-12.md`, Audit table). Under ext the 40 s becomes
  a
  jump and the elapsed value is exact.
- Blockers: none in the refusals (1 or 2 disks, no needs attribute, no
  ram_disks). The runner's `dmsetup`/`delay` target under UML: the module is
  built in (`uml_provides.txt:21`), but NOT CHECKED that these scripts' use of
  `dcfs_bench dm-delay` and busybox `umount` replacement works on UML.
- Loses: the KVM/virtio-blk kernel for these three (the delay target sits
  above virtio-blk on QEMU), nothing else. Tests that exist to prove
  cancellation are about dcfs's code path, not the transport.
- Effort: low. `time_travel = "ext"`, `uml = True`, disk names in the ext order
  (as `idle_long_test` does with a raw `vda`, `BUILD.bazel:4596-4599`), then
  write the assertions.

### 2. pjdfstest `chown` and `rest` shards (6 targets)

On ext4, xfs and btrfs; the `rename` and `rename2` shards are unmeasured.

`pjdfstest_%s_test` matrix (`BUILD.bazel:4182-4192`): the 12-12 audit measured
220-243 s wall with 76-90 s of one-second sleeps for the chown cells, and
313-569 s with 30-45 s for the rest cells (`test-times-2026-12-12.md`, Audit
table). Together about 360 s of waiting. The sleeps are in the suite's own
scripts, not in
`guest/pjdfstest.sh` (grep of `guest/*.sh` found none), so they pass unchanged
under time travel. 1 disk, needs only `module_xfs`/`module_btrfs`
(`test_needs.txt:524-537`), both provided.

- Blockers: none seen in the refusals. Timestamps compare across sleeps; under
  ext the kernel's coarse clock moves in virtual jiffies (INFER). Native twins
  (`pjdfstest_%s_native_test_%s`, `BUILD.bazel:4197-4205`) are cached and not
  worth moving.
- Also: xfs and btrfs images differ from run to run under ext (README
  `3211-3235`), which does not matter here (the verdict is the test's, not the
  image's bytes) but means no bit-identical cache key for those two.
- Loses: the QEMU/KVM kernel. The pjdfstest run is the conformance record on
  that kernel; keep a QEMU twin if russ wants both (then the saving is zero),
  or move and accept it.
- Effort: low to medium; the risk is a kernel-behaviour difference on UML (a
  baseline file `guest/pjdfstest.<fs>.expected_failures` may need a UML
  variant: NOT CHECKED).

### 3. pynfs shards `pynfs_0..3_test` (4 targets, tag `pynfs`, enormous)

`BUILD.bazel:3905-3948`: 668.5 s in the sizing run (comment lines 3942-3945);
the 12-12 audit gave `pynfs_test` 704 s wall with 325 s of lease and grace
waiting. Shards 2 and 3 are the REBT codes that "reboot the server and wait
out a grace period each time" (`BUILD.bazel:3899-3900`). Lease-dependent
tests sleep 1.5 x the lease (`third_party/pynfs/README.md`, LKU10 row) and the
runner sets grace 10 / lease 30 to cut that (`pynfs_runner.cc:90-98`).

- What improves: the largest single waiting block left; with the jump the
  runner could use knfsd's production 90 s grace and lease at no wall cost
  (INFER; a change of the tested configuration, so russ's call); all
  lease-timing-dependent verdicts become deterministic.
- Blockers: `qemu_test` accepts a rootfs under ext
  (`xfstests_ext_rootfs_test_ext4`,
  `BUILD.bazel:6364-6370`, F1540: "a rootfs is served as the next vhost-user
  disk");
  disks 1 + rootfs = 2 of 3. `nfs_server`, `module_nfsd`, `module_nfsv4` are
  provided. NFS runs on the guest's loopback, so no host dependency except the
  disk.
  NOT CHECKED: nfsd under the UML kernel has never run a test here
  (`nfs_test` is not on UML); the Python client under UML. `pynfs` is already
  incompatible with the sanitizers (`BUILD.bazel:3881-3891`), so nothing is
  lost there.
- Loses: the QEMU run of the NFS server on the real test kernel.
- Effort: medium. Cheapest probe first: `nfs_test` (see candidate 6), which
  uses the
  same image, modules and knfsd start.

### 4. cthon04 `tlock1` (2 targets) and `cthon04_failure_test`

`cthon04_tlock1_ext4_nfs3` and `_nfs4`.

12-12 audit: 350/357 s wall with 238/232 s of NFS lock waits (NLM and NFSv4
grace), and 170 s with 66 s for the failure test (`test-times-2026-12-12.md`,
Audit table). The most waiting per target in the suite; about 470 s together.

- Blockers: these are `qemu_cc_test` with a `rootfs`
  (`BUILD.bazel:4108-4128,4136-4160`), and `uml_refusal` refuses `rootfs` for
  every cc test
  (`refusals.bzl:213-251`, "the runner has no rootfs disk"), even under ext
  where
  the shell macro already serves one. Lifting that for ext is a runner/macro
  change. `cthon04_failure_test` additionally needs `proc_children`
  (`test_needs.txt:228`), not in `uml_provides.txt`; it is a kernel config
  option (INFER: cheap to add in `third_party/linux/uml/needs.config`; NOT
  CHECKED).
  It also links `--wrap=` flags (`BUILD.bazel:4119-4122`); NOT CHECKED under
  uml_runner.
- Loses: the QEMU kernel's NLM/NFSv4 stack, which is the thing the differential
  checks against dcfs.
- Effort: medium to high (infrastructure). Rank 4 only because of that; per
  target it is the best saving.

### 5. The `fault_*` family with `real_time` rows (8 targets)

`fault_freeze_test` x3, `fault_recover_test` x3,
`fault_recover_btrfs_unpinned_test` and `fault_selftest_test`.

These carry the eight `real_time` rows (`test_needs.txt:303-362`): a probe
gets PROBE_WAIT tenths of a second (`guest/fault_freeze.sh:107`, "a verdict on
time", `repo_shape_sleeps.txt:15`) and the fault window of dm-flakey is
given by uptime (`guest/fault_recover.sh:116-119`,
`guest/fault_selftest.sh:142-153`,
"11.3c replaces it"). Under ext the window is exact and the `real_time` row
could
go (the first test on the time-travel kernel was meant to decide that, F1503;
no run of these has been done: NOT CHECKED). Other settle sleeps in the same
family:
`fault_backing.sh:88`, `fault_dcfs_lib.sh:168`, `fault_power.sh:348,500,557`,
`fault_shutdown.sh:588-594` (sync interval x2, "time is the subject").

- What improves: a flake class (a window missed on a slow host) becomes
  deterministic; the `expected_skips` "may pass: succeeded without device
  I/O, so no failure was met" entries (`BUILD.bazel:2540-2578`) are symptoms of
  timing
  races, and may shrink (INFER).
- Blockers: all use `ram_disks = True` (`BUILD.bazel:2504-2619`), which the
  shell
  UML refusal lists (`refusals.bzl:545-553`; loop devices on tmpfs). With RAM
  disks
  ext's disk server is not involved at all, so the gain is only the virtual
  clock and the seed. `fault_recover_btrfs_unpinned_test` also has
  `kernel_failure` (refused). `dm_flakey`, `loop`: provided.
- Loses: the QEMU kernel's behaviour on the faulted block device (these tests
  are
  about block-device failures under virtio).
- Wall saved: small (sleeps of a few seconds; 34-46 s per test on QEMU,
  `BUILD.bazel:2512,2565`). The value is determinism, not speed.
- Effort: medium (lift ram_disks for UML, then run and see).

### 6. `nfs_test` (ext4, btrfs; 2 targets)

57 s wall with 12 s of waiting in the 12-12 table; `nfs.sh` already cut grace
and lease to 10/30 (`guest/nfs.sh:335-341`). Same blockers and image as pynfs;
it is
the cheapest way to learn whether nfsd and the Debian rootfs work under UML
ext, which
unblocks candidates 3 and 4. Verdict compares a disk read counter
(`test_needs.txt:494`, nfs.sh:434), which ext makes exact (INFER). Low saving
by itself.
Do as a probe for candidate 3, not for its own sake. `nfs_backing_test` is out
(scsi).

### 7. `fault_ace_a_test`, `fault_ace_b_test`: counts asserted again?

The counts "moved with what the kernel still had cached after the test's
drop_caches and had already written back at a cut or an unmount, not with
dcfs's periodic sync" (`BUILD.bazel:2365-2371`; `cache_trust_allow.txt:30-31`).
INFER: yes for a single boot, if the writeback decisions are a function of
virtual time and the seeded randomness, which is what ext was built to give
(`time_travel_determinism_test`: 20 of 20 equal boots, but its workload is tiny;
`README.md:3200-3202`). NOT CHECKED whether a dcfs workload with a FUSE
daemon, SQLite and 182 sequences is bit-reproducible under ext. The way to
find out is cheap and already built: `uml_boots = 2` fails unless the
TT-LOG lines of two boots are the same bytes.
- Blockers: `ram_disks = True` (the counts are of loop devices on tmpfs, outside
  ext's calendar; so only the seeded virtual clock helps, not fixed disk
  latency),
  `checked_dcfs` (NOT CHECKED under UML), `dm_flakey` fine. Their
  `no-remote-exec`
  tag is being removed separately (as russ said).
- `fault_ace_mixed_test_ext4` is not a candidate: it has a `kprobes` row
  (`test_needs.txt`, read attribution) and `read_attribution = True`
  (`BUILD.bazel:2455-2461`), both refused. The xfs/btrfs cells of the matrix
  have no
  kprobes row; they can follow ace_a/b. `fault_ace_fs_test` (xfs, btrfs) the
  same.
- Effort: medium; the first step is measuring, not moving.

### 8. `write_test` x3 (passthrough wakeup limit)

`guest/write.sh:195-235`: the limit is 32 wakeups where 8-10 is measured with
passthrough and 73-76 without, with a comment that disk waits "a variable number
and more under load, are wakeups too". That is a tolerance of 3x. Under ext
the count is exact (INFER), so the limit could be the exact count, and the
counting window need not be set to dodge disk waits. Needs `fuse_passthrough`
(provided). Cost: low, but the gain is a stronger assertion, not time.
Do a determinism run first. NOT CHECKED: whether a voluntary-context-switch
count is
stable across UML boots (it depends on the guest scheduler under virtual time).

### 9. Shell tests with 1-3 s settle or sync-interval sleeps (about 15)

`atime_test` x3 (`atime.sh:198`, 2 s), `setattr_test` x3 (`setattr.sh:187,268`,
1 s), `copy_test` x3 (`copy.sh:169`), `power_test` x3 (`power.sh:245`, 2 s vs 1
s
sync interval), `enospc_cache_test` (`enospc_cache.sh:318`, 3 s vs sync
interval 2), `memory_test` x3 (`memory.sh:127-143`), `release_leak_test`
(`release_leak.sh:154`), `rename_test` x3 (`rename.sh:479`), `lifecycle_test`
(`lifecycle.sh:109`). Each saves 1-10 s and turns a guess into an exact
order. Individually below the bar; as a batch it removes a handful of
"settle" sleeps and could retire entries of `tools/repo_shape_sleeps.txt`
(it is shrink-only). None of them is slow; I would not move them for time.
Loses: the KVM kernel run of each. Move only if the settle becomes a flake
(none documented in what I read: NOT CHECKED).

### 10. `fault_power_kill_test` x3 (11 scenarios each; local-power-cut test)

`BUILD.bazel:2249-2275`: "the same five power cuts as fault_power_test with a
real one:
the host kills QEMU at the cut and a second boot ... validates drop-writes as a
model of a power loss". Ext now has a real cut:
`cut at disk D write K keep {...}`
with sector masks and a reboot from the cut images (`README.md`, "The request
log"; F1540 "Then:"; `time_travel_cut_test`, `BUILD.bazel:881-900`). That is an
exact, enumerable power loss where QEMU is killed at a marker. 
- Blockers: `power_cut` is refused for shell tests (`refusals.bzl:545`); a
  scenario's marker has to be mapped to a `disk D write K` selector using
  `time_travel_request_log` (one target per scenario, which russ's rulings want
  anyway: `deterministic-sqlite-durability-2026-12-16.md`, rulings list);
  `ram_disks` is not set here, so the disks are served by ext (good);
  `boots > 1`
  is refused for shell tests too (`uml_boots` exists on cc tests only: NOT
  CHECKED for qemu_test).
- Gain: determinism and exact placement of the cut; 33 targets become
  precisely named cases. Loses: a real machine kill on QEMU.
- Effort: high; this is a design step, not a flag.

### 11. xfstests: only a few tests

xfstests shards (23 x 3 file systems, `BUILD.bazel:6220-6230`; slow, notrun,
heavy,
native variants) wait little; the cost is emulated CPU and dcfs's CPU
(`xfstests.slow` reasons: "daemon CPU-bound"; `test-times-2026-12-12.md`, "Where
the time goes"). So the gain there is plain UML, not ext, and
`xfstests_1_test_ext4`
and the five heavy tests already run on plain UML
(`BUILD.bazel:6227,6186-6193,6295-6304`).
What ext could still add (INFER): `generic/604` (excluded because it races an
unmount against a mount and fails half the time on ext4,
`guest/xfstests.excluded:15`) and `generic/208` on btrfs (2 of about 24 runs
fail by ENOSPC while dcfs's periodic syncfs runs, F1527,
`guest/xfstests.btrfs.excluded`):
under ext the race resolves the same way every run, so each becomes a
reproducible pass or reproducible fail. That is a debugging aid rather than a
fix. `generic/650` needs a second CPU (`second_cpu`), so shard 15 stays.
Blockers for any xfstests ext shard: disks = test + scratch + rootfs = 3 (the
limit), already met by `xfstests_ext_*`.

### 12. `noisy_kernel_test` and the weekly noisy job

`BUILD.bazel:2027-2034`, `README.md:3160-3166`: the noisy job runs the kernel
with
default writeback sysctls to shake out timers; a UML noisy guest exists but has
one CPU. Under ext the writeback timers fire at seeded virtual times, so a
noisy failure becomes replayable (INFER), which the plain noisy job is not.
This is also what F1563 (periodic writeback untested;
`docs/plan/followups/F1563.tsv`) asks for. A new test, not an
existing one. NOT CHECKED: whether the daemon's own sync timers and the kernel
flusher
interleave deterministically.

## 2. Targets I would not move, and why (grouped)

| Group | Targets | Reason (READ unless marked) |
|---|---|---|
| Already ext | `idle_long_test_uml`, `xfstests_ext_*`, `time_travel_*` (disk_clock, disks, schedule_*, cut, cross_disk_*, determinism, random, unseeded_random, mounted_*, image) | `BUILD.bazel:750-1091,4594,6364-6385` |
| Plain time travel on purpose | `time_travel_iowait_test` | calibration busy-loops (F1540) |
| Needs smp / second CPU / cpus > 1 | `stress_short/long/random_test_*` (9, incl. `stress_random_test_ext4`: cpus 2, `fsstress -p 8`, `no-remote-exec` for 3468 of 3600 s: `cache_trust_allow.txt:33-34`), `bench_full/readdir/write_test`, `cpus_test`, `flight_pages/reader/recorder_test`, `xfstests_15_*` and `xfstests_notrun_2_*` (generic/650 hot-plugs CPU 1) | UML has 1 CPU (`uml_provides.txt:7`); `stress_random` is a race test and ext's idle-jump clock cannot make it faster or more informative (INFER) |
| Needs kprobes / tracefs / BPF | `flight_probe_test`, `cost_attribution_test`, `cost_collection_test`, `sync_point_cost_test`, `backing_test`, `kernel_facts_btrfs_commit/dio_test*`, `fault_ace_mixed_test_ext4`, `tools:nfs_stock_trace*` | `uml_provides.txt` omits kprobes |
| Needs a kernel facility UML lacks | `kernel_facts_test_*` and variants (kprobes? not all; `virtio_disk_names`), `kernel_facts_failslab_test` (fail_alloc), `per_open_flags_test_*` (cachestat), `scsi_disks_test`, `nfs_backing_test` (scsi), `xfstests_slow_15/16_*` (thp), `syscalls_extra_test` (rseq, kprobes), `mount_dcfs_systemd_test`, `deployment_systemd_test` (systemd image, reboots), `fault_power_kill` before the schedule work (killable machine) | needs absent from `uml_provides.txt` |
| Kernel failure expected, kill_on or other runner features | `casefold_tune_oops_test`, `kernel_bug_*`, `flight_channel_kill_test`, `flight_recorder_kill_test`, `boot_test`/`tcg_boot_test`/`removed_test_ext4_tcg`/`syscalls_tcg_test` (the accelerator is the subject), `run_qemu_verdict_cc_test` (kvm), `sysrq_hang_test` (sysrq) | `refusals.bzl:213-251,315-330,545-553` |
| Real time on purpose | `idle_short_test` x3 | its README row says it keeps the QEMU virtio idle behaviour for 60 s (`README.md:3176-3178`); an ext twin saves nothing because the QEMU run stays |
| `quiet_kernel_test` | 1 | "nothing happens by itself in 10 s" is a claim about the real kernel's timers (`guest/quiet_kernel.sh:1-14`); a time-travel version would be a different test |
| CPU-bound, nothing timing-dependent | `sibylfs_*` (sample/full/native), `setid_diff_test_*` (24+ cells, 62-369 s), `names*`, `create/rename/handles/credentials/crash_test`, `golden_test`, `daemon_costs_test`, `sparse_copy*`, `trim_label*`, `xattr_limits_test_*`, `dio_alignment_test`, `request_counts_test`, `syscall_traces_test`, `invariant_checks_on_test`, `passthrough_test`, `readonly_test`, `enospc_backing_test`, `cache_permissions_test`, `help_test`, `readdir_boundary_test` | ext adds no wait to remove; the only gain is plain UML (CPU), a different question. `xattr_limits_test_ext4` and `disk_counters_test` are already on plain UML (`BUILD.bazel:1083,7624`) |
| Unit tests in guests with fake clocks | every `dcfs/*_test` guest target (about 50), `pynfs_*_test` helpers, `memory_selection_test_*` | `dcfs/dir_cache_fs_test.cc:4801-6388` uses `clock_.AdvanceTime`; the only `SleepFor` in `dcfs/*_test.cc` are in `backing_test.cc` and `syscalls_test.cc` (grep count 1 and 2); `dir_cache_fs_slope_test` (610 s, CPU) measures cost, which ext's clock does not see |
| More than three disks, a systemd image or a RAM-only design | `caller_capabilities_test` (4 disks, `BUILD.bazel:7089`), `ram_disks_test`, `kernel_facts_test_*` (3 disks plus ... NOT CHECKED), `rename_crash_test` (3 disks, plus hold build) | `kUmlExtMaxDisks = 3` |
| Being replaced | `sqlite_durability_test{,_ext4,_xfs,_btrfs}`, `sqlite_durability_short_test` | `deterministic-sqlite-durability-2026-12-16.md` Summary 5 and F1540 "Then:": cut targets under ext replace them. Their 3-vCPU `cpus_faster` rows (`test_needs.txt`) go with them. |
| Tests of the harness, not guests | the host-only `cc_test`/`host_sh_test` targets of `test/qemu` | no guest |

I did not list `xfstests_*` shard names one by one: 69 + 61 + 29 + 15 + 12 +
native twins, all CPU-bound apart from the few tests in candidate 11.

## 3. The three I would do first

1. The dm-delay trio (`cancel_inventory_test`, `cancel_test`,
   `mount_dcfs_test`).
   Low effort (shell tests, no refusal, modules provided), and it is the one
   place
   where ext turns a number the test only prints (`cancel_inventory`) and a
   time-bounded verdict with a TCG margin (`cancel_test`: "2 s (8 s under TCG)")
   into exact assertions, with `mount_dcfs_test`'s 40 s saved on top.
2. pjdfstest `chown` and `rest` shards (6 targets). About 360 s of one-second
   sleeps in the suite itself, no blocker in the refusals, and 12-12 shows them
   among the longest waiting. Run `nfs_test` under ext in the same step as a
   probe for
   nfsd under UML.
3. pynfs shards (4 targets), after the `nfs_test` probe: the largest waiting
   block left (325 s of 668 s) and the chance to test with production lease and
   grace times. Then cthon04 `tlock1` nfs3/nfs4 once the cc-test rootfs refusal
   is lifted for ext (about 470 s together, the most waiting per target, but an
   infrastructure change).

For the three named separately: `fault_ace_a/b` could have their counts
asserted only after a determinism run (candidate 7); `stress_random_test_ext4`
is not a candidate.

## 4. Not checked

- Any measured UML-versus-TCG speed for these workloads; any timing under ext
  of the candidates (nothing was run).
- Whether nfsd, lockd, the Python pynfs client, dm-delay's user tools, `strace`
  and `dcfs_bench` work in a UML guest in these scripts.
- Whether `checked_dcfs`, `dcfs = True` with `wrapped` link flags, `block_size`
  and `plain_dcfs` initramfs variants are accepted by the shell/cc UML path (the
  refusal functions do not mention them; `xattr_limits_test_ext4_uml` shows
  `dcfs = True` works on plain UML).
- Why `cancel_test` lost its `real_time` row.
- The pjdfstest `rename`/`rename2` shards' waiting; `setid_diff_test` waiting.
- Whether a FUSE daemon workload is bit-reproducible under ext beyond the small
  tests of `time_travel_determinism_test` and `time_travel_mounted_*`.
