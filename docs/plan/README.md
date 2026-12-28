# dcfs plan

The plan for dircachefs (dcfs) after the original plan was completed on
2026-10-04. Phases are numbered in execution order; each has its own file
under `phases/`. Every phase writes its tests first and shows them failing
before the fix (see `process.md` and `/AGENTS.md`).

- `execution.md`: the schedule of October 2026 in waves of parallel lanes.
  History: nothing is scheduled from it now.
- `process.md`: how phases are executed (conventions, subagent waves,
  models, review, budget).
- `history.md`: the original plan (its Phases 0-7, all done) and
  amendments 1-20. Its phase numbers are unrelated to the ones below.
- `log.md`: the execution log, including items waiting on russ.
- `decisions.md`: what was decided while planning these phases, what was
  rejected, and why.
- `notes/`: background verified while planning (kernel facts, the LKML
  discussion and libfuse_passthrough).
- `review-fixes.md`: fix steps R1-R3 from the 2026-10-06 review of waves
  1-2 (merged 2026-10-06).
- `audits/`: the race, crash, tri-state, style and test-coverage audits
  from the original plan.

To resume: read `/AGENTS.md`, this file, `decisions.md`, then the next
phase's file; `log.md` says where things stand.

## Order

| # | Phase | Status |
|---|-------|--------|
| 1 | [AGENTS.md](phases/01-agents-md.md) | done 2026-10-05 (reviewed by russ) |
| 2 | [Fix: world-readable cache database](phases/02-fix-cache-permissions.md) | done 2026-10-05 |
| 3 | [Drop the kernel patch; download and build the test kernel](phases/03-drop-kernel-patch-and-build-test-kernel.md) | done 2026-10-05 (deprecated patched-kernel path removed with Phase 4's wiring) |
| 4 | [Pinned host tools; `third_party/` convention](phases/04-pinned-host-tools.md) | done 2026-10-06 (R3: scratch filesystems from pinned mkfs tools, 4 KiB blocks) |
| 5 | [CI runs the QEMU suite](phases/05-ci.md) | in progress (5.18 virtio-scsi for the systemd guest's disks done 2026-10-19, 37c2990a..9957121c (CI coverage green; main was red); 5.19 run-qemu.sh `[:` error done 2026-10-19 (c5162181); 5.6-5.11 queued 2026-10-18 from the time analysis: disk-cache bound, shard balance, style test off coverage, mount_dcfs split, warm sanitizer caches, shard manifest; 5.15-5.17 queued 2026-10-18 from the cache audit, for soon after the Friday 2026-10-23 reset: layered guest image, per-test budget slices, dir_cache_fs_test split; 5.13 merged 288385e7 2026-10-18 (wave 3 needs fast, sanitizer runs weekly, systemd test medium); 5.1, 5.2 done 2026-10-07: workflow green under act for fast/presubmit, not yet published; ASan tier red: see log; 5.3 OSV done 2026-10-07; 5.3c narrowed the gate to shipped dependencies (abseil, gloop, libfuse, liburing, numactl, SQLite, matched by git commit): `osv` job is green under act, the 101 test-only Debian findings are informational; 5.14 osv covers every pin queued 2026-10-18 (not started); 5.4a test cache trusted, no forced rerun, 2026-10-07; 5.5 minimum-kernel 6.9 runner scheduled 2026-10-12) |
| 6 | [Test tiers and test speed](phases/06-test-tiers-and-test-speed.md) | in progress (6.1 tiers done 2026-10-06; 6.3 first fix merged, 6.3b tool builds config-independent; 6.2 guest memory right-sized 2026-10-07; 6.4a-d 2026-10-08 56980ad: host-only tests skipped under sanitizer/coverage configs (100 of 226), destroy_test 20k, suites sharded 3 ways in CI; 6.5 scrub merged 2026-10-09 6bf6bdb: nfsd grace/lease (nfs_test 221 s to 48 s), mmapwrite usr1, release_leak on the warning, the ASan bench OOM explained, `testutil waitmount`/`waitline` event waits replacing the polls, pjdfstest chmod moved for CI to judge) |
| 7 | [Pinned toolchain, coverage, warnings, UBSan, clang-tidy](phases/07-toolchain-coverage-warnings-ubsan.md) | in progress (7.1 pinned clang done 2026-10-07 f218d45: LLVM 22.1.8 via toolchains_llvm, static lld/libc++, hermeticity build; 7.1b sysroot-or-Alpine-clang follow-up; 7.2 coverage done 96c53e1 (baseline dcfs/*.cc 92.4% lines, 73.3% branches; CI coverage job); warnings audit merged 55caee3 (-Werror scoped to our sources, links fail on warnings: 7.3's scoping half); 7.4 UBSan done 1a65836 + 7.4b 56980ad (memory tests sized by reclaim, asan/ubsan as sharded jobs, osv restores the repo cache); 7.1b sysroot done in lane-6 pending merge; 7.3/7.5-7.7 planned); 7.1b merged 2026-10-08 508ad34: no host compiler, libc or headers (LLVM 22.1.8 + Debian 12 sysroot in @dcfs_llvm, 1.9 of 11.6 GB extracted, clang.cfg pins sysroot/lld/compiler-rt/libunwind/libc++ and reaches sandboxed actions, hermeticity gate + self-check, extract_test, glibc in the shipped SBOM; host still provides glibc >= 2.36 to run clang, bash/mktemp/realpath/rm, /bin/sh + dirname for the Alpine wrappers, rules_distroless tar/grep for the test rootfs); 7.6a merged 2026-10-11 033618e (Google-rules reformat of 87 files, //tools:format and format_test; 7.6b pins buildifier/shfmt/shellcheck after the reset); 7.3/7.7 next; 7.1c merged 2026-10-09 dea789b (sysroot glibc to trixie 2.41-12+deb13u4 from the same snapshot, merged-usr links added by extract.py, four `<runtime>` banned-symbol allows for libc.a members, the shipped-debs OSV scan gates with 21 ignores expiring 2027-01-06; hermetic, reproducible and fast tiers green); 7.1d merged 2026-10-09 704f11e (fsuuid_compat.h and an FS_CASEFOLD_FL shim gone; FS_IOC_SHUTDOWN stays, the sysroot lacks it); 7.2/7.4 coverage under sanitizers active merged 2026-10-12 db7f38b (coverage_asan_build, coverage_ubsan_build, +256 MiB RAM in QEMU, coverage:asan/coverage:ubsan in .bazelrc, ForkSplit fixed) |
| 8 | [Coverage close to 100%](phases/08-coverage-to-100.md) | in progress (8.1 gate merged 6788fc6: baseline 92.40/73.30, ratchets up; cheap gaps in lane-5; 8.2 survivors #1/#3/#4 killed 4af0981; 8.2b merged 55d0128 (two more survivors killed; a 60-mutant sweep: 51 killed, 7 survived -> 8.2c); 8.1b merged 803ecab (the gate fails on drops only; a rise is a note); 8.2c merged 6757e55 (nine survivors killed, one equivalent listed in tools/mutation/README.md; the harness got a fake kernel passthrough via --wrap of fuse_passthrough_open/close); 8.3 cheap gaps merged 56980ad; 8.4 merged 2026-10-08 1b2fb6d: default_permissions required (INIT refused without it, ACCESS fails closed), dead openat2 wrapper and FuseRequest move/default constructors deleted, read fallback covered in the harness; the dcfs-over-dcfs variant is impossible, see the phase file); 8.2e + 8.2f merged 2026-10-09 fd8f607 (11 of 12 survivors killed by tests under the 25.4 rules, the 12th already listed equivalent); 8.5 merged c6b8e20: deficit recovered (lines 96.50% / branches 81.25%), baseline raised to 96.50/81.24; refinement aad3117: Finding 1 AbslStringify on Op and Request in protocol_events.h, fuse_ops.h declarations dropped) |
| 9 | [File names are bytes](phases/09-file-names-are-bytes.md) | done 2026-10-06 (mountinfo/fstab/exports escaping in Phase 15; flag paths in main.cc deferred) |
| 10 | [Benchmarks](phases/10-benchmarks.md) | done 2026-10-06 (baseline recorded; readdir was 27x slower than the backing, 8x after the v3 indexes: 916 ms vs 114 ms for 10k entries, 2026-10-07; reduction plan in log) |
| 11 | [Crash, stress and failure testing](phases/11-crash-stress-failure-testing.md) | in progress (11.1 harness + first fault/power-cut tests merged 2026-10-08 ba7687d, no violations; 11.1b merged 461edcf (a cache-disk I/O error is EIO, not EAGAIN); 11.2 merged f3a2d2b (fault tests over ext4/xfs/btrfs, real power cuts with a verdict on both boots and a kill-mode self-check, ACE sequences a/b/fs on the checking build with negative fixtures, `testutil fsync`/`syncfs`; CI: asan limit 240 min); 11.6 fsfreeze running, lane-5; 11.2b merged 0beb46e (fsstress + fsx from a pinned xfstests, short/long/random modes, three comparisons against the backing, per-op success floors, self-check of the comparison; CI's shard lister now excludes `manual`); 11.6 fsfreeze merged 5840bf0 (what blocks and what does not; finding: a mutation held in a backing syscall blocks the whole single-threaded daemon, cached reads included; `testutil sql` read-only queries of the live cache); 11.3 merged 18c077a (fault_recover_test: 60 cells, outcomes marked asserted/truth-only/skip; bounded flakey window with a self-check; unpinned btrfs reproducer with an expected kernel WARNING); 11.5 + 11.4 merged 9374050 (shutdown ioctl tests over three filesystems; read-only-superblock guard at sync points and start; out-of-space tests; a create that reached the backing but could not be recorded replies EEXIST when the probe found it); 11.5b merged ff5e35b; 11.3b merged 2301c18 (ESTALE from a handle open is checked by name, present and unknown names, EIO when the object is still there or the check cannot run); 11.4c asan_mem for the enospc/shutdown tests merged; 11.5 + 11.4 merged; 11.7 identity oracle after every crash + row-durability checker rule approved 2026-10-09, first free lane) |
| — | **Trial point:** [21.1 trial on a spare disk](phases/21-real-hardware-checks.md) (russ, manual) | after 11 |
| 12 | [Formal model (TLA+) and trace validation](phases/12-formal-model-and-trace-validation.md) | 12.1-12.2 done 2026-10-07 (two review rounds; russ to read formal/README.md); 12.3 revalidation model done 2026-10-07 (2c3d79c); 12.4 inode lifetime done 2026-10-07 (def2352); 12.4b fixes merged 2026-10-08 (7136ac2: schema v5, stub ids monotonic, recovery probe, sweep at every start); 12.5 identity model merged 2026-10-08 (e3fe0aa; Phase 14 finding recorded); 12.6 + 12.7 merged 2026-10-08 5776861 (RecoveryIdempotent/CrashSafe through recovery, crash during recovery, effect points; 12.6b: recovery keeps rows dirty until a sync point, daemon crash vs power loss in the model, two known_bugs variants; large_test eternal: 9.16M states); 12.7b reply observability merged 2026-10-08 5094b31 (ReplyObservable over the backing's states, errno classes, traces carry the answer and the errno sent, two known_bugs, MC_large 10.24M states ~2000 s on the runner); 12.7c + 12.11 merged e05b345 (attribute-change End as a model step and trace event for directories; file-level changes still rely on the harness tests: 12.11b per-file trace); 12.8 merged 2026-10-09 638590d (bSeq: an ordered sequence of backing states since the last sync, `Reorder` seq/metaprefix/ext4, directory-fsync switch, Ferrite litmus configs under limitations/ and MC_litmus_*, `CrashRefines` for D; after the 23.8 merge F stamps from bSeq and `CrashRefines` covers D only; MC_crash_ext4 357k / metaprefix 292k states; three Opus rounds); 12.9/12.10 planned; formal expansion approved 2026-10-09: 12.12 audit done 2026-10-09 (notes/formal-coverage-audit-2026-10-09.md: G1-G24, a latent crash gap G5 in create vs a concurrent parent fill, order for the whole formal queue); 12.12a oracle hygiene merged 2026-10-10 20da809 (20 of 22 unbitten properties now have a premise test, two hold by construction; Trace.cfg checks TriState/CacheNeverWrong/CrashSafe/DurableSetSound on traces; MC_nolock_small in the medium tier; negative logs for the guard-decision checks; TLC coverage reports gated; a two-name CrashRefines variant); 12.13 tool merged 2026-10-09 9f5d17f (TLA+ mode of the mutation tool; first run 11 killed / 9 survived of 20 on the small tier; weekly mutation-tla job; the sweep follows 23.11); 12.14 merged 2026-10-10 73ed7e5 (the durability abstraction holds on ext4/xfs/btrfs under dm-log-writes replay incl. the torn WAL writeback: 48 reordered states per run judged, 0 violations; gaps listed), then 12.13 model mutation, 12.11b/c per-file and cross-directory trace, 12.10 generated tests (never checked in); 12.14-12.17 approved 2026-10-09 ("Yes to all"): SQLite durability abstraction tested, runtime checks derived from the model, a refinement target, the wrapper handoff modelled; 12.18 spike done 2026-10-11 849f372 (SibylFS trace checker discarded as oracle due to format impedance, synthetic metadata, and lack of crash semantics; retained as 12.16 reading reference); 12.24 name-length hybrid merged 2026-10-18 (32ea4ab, 2552c4a: names over the backing's f_namelen go to the backing; LongNames in the model); 12.25 TLC tests declare their resources done (`58db2da6`), numbers filled in from the time analysis (notes/time-analysis-2026-10-18.md); 12.26 faster model checking without weaker checks done in part, checked 2026-12-28 (SYMMETRY on large safety configs, hot operators, measured classes, pre-review runs, later split of dcfs.tla, item 6 moved to 12.27); 12.27 unit tests of the spec: items 1 to 3 and 7 done, the rest queued (mechanical checks on the TLA+ model: config and frame completeness, orphaned properties, vacuity, spec mutation, branch coverage, model-code names, symmetry soundness, generated state counts, and the CacheDurable soundness check, which fails closed with no CI backstop); 12.28 TLC output streams to test.log done 2026-10-20 (aeac8fa1, after a CI runner hang with an empty log); 12.13c (SANY-based TLA+ mutator) and 12.13b (survivor sweep) queued 2026-10-20 in M0 (clerk batch 55) |
| 23 | [Semantics gaps: mmap/FORGET reconcile, removed objects, relatime, O_TMPFILE/copy_file_range/reflinks/ioctls, boundary stubs](phases/23-semantics-gaps.md) | done 2026-10-07 (23.1-23.5 e5c27cc; 23.6 held fd + 23.7 review fixes a64e666, two review rounds; one open investigation, see phase file); 23.8 atime from the held fd + cache-only directory/symlink atimes and 23.9 LINK of a removed object answering as the backing merged 2026-10-09 8ea5743 (schema v6, model file F with three known_bugs and two limitations, checker rule open-file); 23.10 directory-level dirty set: model half reported 2026-10-09 (d49aa87, lane-1), closed 2026-10-09 as investigated (directory-only marks unsound; branch kept unmerged, 12.12 says what to salvage); 23.8b merged 2026-10-09 162fd19 (FSnapView was not a congruence; fixed; no-VIEW ground truth passes, 23.8 results stand); 23.11 born-dirty create merged 2026-10-10 421b2aa (model and code; the ghost-row fix proven by the ten mixed-fault sequences that failed on main now holding on ext4/xfs/btrfs; create fsyncs 1n+1 -> 0n+1; Fable-reviewed); 23.13 stubs for submounts and btrfs subvolumes present at start queued 2026-10-17 (M2, required for M3; russ's `mount -t dcfs` + `mount -o bind` deployment is its acceptance test); 23.15 widened 2026-10-18 (per-open flags on the declined path, audit table first); 23.16 passthrough required at mount CANCELLED 2026-10-18 (russ's ruling: the fallback stays in full; branch step-23.16 in lane-2 kept unmerged, do not merge); 23.17 deleting the declined write path deferred until kernel-patches row 10 ships (not moot); 23.18 (comment cleanup for the cancelled 23.16) done 2026-10-19; 23.19 (readahead hints reach the backing, ELOOP INFO line) queued 2026-10-19 (not started) |
| 24 | [Alpine series pins for the kernel and host tools](phases/24-alpine-series-pins.md) | done 2026-10-07 (d0b2cc2: kernel linux-virt 6.18 + QEMU, e2fsprogs, xfsprogs, btrfs-progs, busybox from Alpine v3.24; ~30 min of cold compiles -> 22 s fetch; two review rounds); 24.1 SELinux under Fedora's default policy queued 2026-10-18 (backlog, low priority, not started); 24.2 minimum kernel 6.12 from Alpine v3.22 queued 2026-10-18 for Thursday 2026-10-22 (not before; not started) |
| 25 | [Style convergence](phases/25-style-convergence.md) | in progress (25.1 done 2026-10-07 2f5515e; 25.1c done 752c573: every syscall through syscalls.h, enforced; 25.2 at a quiet point after 26.2/26.10/22; format items in 7.6/7.7); 25.3 logging levels + Status message rules merged 2026-10-08 (docs 7d8fab7, code 76ab735: 12 sites WARNING->ERROR, log-or-return pairs removed, ProducedByDcfs marks dcfs's own errors so the reply handler logs ERROR only for those, INFO lifecycle lines, --v=1/2/3; post-merge review: no safety issue; 25.3b follow-ups merged b3355fc: failed replies and process errnos are dcfs's own, idle line at the first backing call with a 60 s constant, fsync sync points at --v=1, NotFound exclusions, cancel.sh asserts through --v=2, coverage baseline 95.97/79.22); 25.4 merged d5eb185; 25.5 one-abstraction-over-variants and branching-discouraged rules merged 2771f62; existing tests convert in 7.5/7.5b (ASSERT_THAT 854 vs EXPECT_THAT 860 today); 25.7 + 25.8 merged 2026-10-09 704f11e (the rule, the inventory, repo_shape `no_test_only_comments`; the tips' precedence in style.md and the agent definitions; 7.1d's shims with it); 25.7b merged 2026-10-09 a10f58c (the peer gone: a read-only `events::Bookkeeping` view the check hooks receive, tests tamper a copy, repo_shape refuses testonly friends); 25.9 no intentional crashes done 2026-10-12 cee5005 (converted remaining crashes to Status/RET_CHECK, ForkSplit exit status, BecomeDaemon StatusOr, PoisonBacking on credential restore failure, removed all 23 check_in_production entries); 25.12 merged 2026-10-10 7c23d43 (absl::FixedArray for the 11 sized-once buffers, a repo_shape check with a one-entry allowlist); 25.10, 25.11, 25.13, 25.14 queued; 25.14 merged 2026-10-10 cf12b7d (no dcfs:: inside namespace dcfs at 40 sites, DcfsErrnoToStatus → ProducedErrnoToStatus, DcfsMountDevice → MountDeviceOfFuseDcfs, two repo_shape rules with no allowlist); 25.15 merged 2026-10-10 (the short status macros enabled; SwitchTo in russ's shape with setfsuid/setfsgid wrappers returning Status; three carried-status ladders rewritten; first dcfs-style-reviewer pass, six rulings into style 1.6a); 25.19 merged 2026-10-10 7c92256 (docs/abseil-utilities.md); 25.21 merged 2026-10-10 66e0848 (clang-tidy aspect with the full check set and nine clang-query matchers under //tools, 1354 allowlisted findings as the backlog; placement fast-vs-presubmit open for russ); 25.22 census merged 2026-10-10 e1d0b95 (pattern counts, no reading pass); 25.17 merged 2026-10-10 4b804dc (835 macros to the short names, 38 nodiscards gone, banned_std and iterator_pair allowlists emptied, deps declared); 25.23 part 1 merged 2026-10-10 4608f4f (the style_fix run target; include-cleaner 570→393, designated-initializers 60→0); 25.23 part 2 merged 2026-10-11 b49c64f (include-cleaner 390→88 by hand, seventeen auto-fix checks to zero or near; the judgement checks remain for 25.25); 25.16, 25.20 parked per the Queue; 25.34 merged 2026-10-18 by fast-forward to 45b64446 (guest tests in C++: status_wire, testonly::RunCommand, DcfsMount with optional pid, kernel_facts_test a manual weekly qemu_cc_test with its own image; two style-review rounds closed; InChild reap test queued as a 25.34 follow-up); 25.28b merged 2026-10-18 by cherry-pick onto main as 9d6468d3 (28 commits after 76ee744a; the sync interval bounds the cache's durability lag; evidence in log.md, clerk batch 19); 25.28f queued after 25.28b merges (the periodic sync point fsyncs its dirty directories, not the backing's syncfs; not started); 25.41 dependency injection drafted 2026-10-18 (Gemini 4 Argon, reviewed by the orchestrator) and approved by russ 2026-10-19 (unblocks 25.35, 25.36, 25.38; notes/dependency-injection-2026-10-18.md); 25.42 pidfds over pids (queued, after the 2026-10-23 quota reset); 25.45 items 2 and 3 merged 2026-10-19 (b1349d6e: repo_shape 80-column and split-span rules; e716d5dc: commit_subjects.sh width and trailer checks; acff136c wraps the lines the new rule caught), the rest queued after the 2026-10-23 reset; 25.47 procedures as skills and scripts queued 2026-10-18 (after the 2026-10-23 reset), its Stop hook merged 5632b3ae 2026-10-18 (silent for dashboard news, blocks only for the clerk queue); 25.48 foreman single mode done 2026-10-19 (fa037f4a..1565b72d; rewritten from research mode); 25.49 done 2026-10-19 (1887e3ea..fe4f9953; 25.49a merged 8779ff6d: the delegate-down rule, agent definitions, dcfs-foreman skill); 25.50 clerk-queue rejects flags done 2026-10-19 (cef83075..626595ad); 25.52 mechanical test-first evidence done 2026-10-19 (81299351..d82f8168: `tools/test_first_tool` at merge, process.md rule-reviewed-slices 4a); 25.51 repo_shape CLI checks done (`64eadc13` and predecessors); 25.56 refusal tests for `qemu_test.bzl` done 2026-10-19 (afe0b169..5420d7c4); 25.54 dashboard upload survives a denied asset done 2026-10-19 (05008e7f); 25.58 CamelCase function names enforced done 2026-10-19, 57bb615e..99fdde5c (clerk batch 49, M0 before 25.57) |
| 26 | [Bumpers: narrow checks around generated code](phases/26-bumpers.md) | in progress (26.1, 26.8, 26.9, 26.13 done 2026-10-07; 26.3 and 26.4 done 2026-10-07; 26.2 done 4511503 (checking build in the small/medium tiers; +5-15% fast, +25-35% presubmit); 26.6 started (lane-3); 26.7 and 26.10 done a6b86df; 26.5 done 6788fc6 + 26.5b 4af0981 + 26.5c 1be6511 (mutation-changed and subjects as their own jobs, cold input, cold timeouts, trace test split); 26.6 done (fault sweep by call site: 49 sites, 111 iterations, +4 s to fast, no violation) and 26.4b done (one observer, request budgets, slope tests) pending rebase/merge; 26.6 approved as a try, must report its runtime; 26.11 after 25.2; 26.12 done 96c53e1); 26.4b + 26.6 merged 2026-10-08 b866c15 (ProtocolEvents observer, request budgets, slope tests, fault sweep; 26.6 cost: +4 s fast tier, 26 s in the guest); 26.5d merged 0f73230 (eight operators, arid rules, seeded sampling, equivalent.txt, per-operator reports, baseline run, flaky detection, time budget; the per-push job reports survivors in its summary instead of failing); 26.14 quiet kernel merged 2026-10-09 b0d57de (writeback sysctls off in guest/init, vfs_cache_pressure kept at 100 because a low value starves drop_caches, one vCPU by default with CONCURRENT_CPUS for stress/cancel/pjdfstest/bench, coverage_diff check and determinism note; follow-ups 26.14b/c/d in the phase file); 26.14c merged 2026-10-09 8f0d3c2 (lost profile-counter updates between the daemon's threads: atomic counters under coverage, the gate rejects 2^31+ branch counts, docs/coverage.md created); 26.15 kernel bug reports merged 2026-10-09 badacf3 (reproducers, manual guest proofs, the btrfs cause proven spurious, drafts; russ sends); 12.13 model mutation tool running, lane-5; 26.14d merged 2026-10-09 dae95e1 (a fixture bug: forged requests carried pid 0 and hit the rate-limited groups WARNING; two credentials tests added); 26.16 merged 2026-10-09 86a3775 (profiles per job in the summary and as artifacts; CI re-extracted @dcfs_llvm on every job: about an hour of runner time per push); 26.16b merged 2026-10-09 4e21a50 (the output base's extracted toolchain cached by pin hash, 0.58 GB; verify on the second push); 26.14e merged 2026-10-10 628af12 (the DCFS_NOISY knob with self-checks both ways, the weekly six-runner noisy job, the mixed-fault generator whose 22 pinned sequences show the 23.11 ghost in ten on today's main, a handle-based identity oracle); 26.17a RAM-backed guest disks merged 2026-10-10 3e0c778 (loop over tmpfs, 13 fault targets, mem from measurements, a fault_recover silent pass found); 26.17b deterministic budgets merged 2026-10-11 7b713f6 (CPU budgets with 100% tolerance, I/O counts to io_budgets.txt, wall time hang guard, load-starvation flag, non-SMT core pinning, xfstests cost lines and shard budgets); 26.18 end-to-end assertions and oracles in C++ with googletest's structured output merged into test.xml, approved 2026-10-09, after 26.17 and the quota reset (Friday 2026-10-16); 26.14f merged 2026-10-09 6d74ef5 (ForkDaemon returned in both processes under shared continuous-mode counters; ForkSplit primitive, per-test artifact check, fork fixture in coverage_pipeline_test); 26.20 CI triage merged 2026-10-10 9fd3ff2 (the three shard failures of run 38018425705 were test bugs: an octal uptime_ms, exportfs -f before the asan daemon served, xfs committing its log between the persistence point and the cut); 26.21 CI triage merged 2026-10-10 ca65a1c (the snapshot helper read files with O_NOATIME after a power cut's clock regress moved atimes; stress_short 320 MiB under coverage); 26.22 CI triage merged 2026-10-10 010ba9a (fsck.cc was the coverage drop: tests for every uncovered path; the xfstests guest now mounts fusectl so umount waits; collect-logs cp fixed; the btrfs hour-long hang not reproduced, open); 26.24 CI triage merged 2026-10-11 67652b7 (an xfs-only harness race in the ACE dropahead window, quiesced before the operation; the lasting fix parked as 26.25; coverage baseline 96.26/80.85); 26.44 (a TCG boot test) merged 2026-10-18 (78627a6f, cf6a28ff, b79135fd: the boot test under forced TCG, the CPUID check, and TCG smoke variants of a unit test and an e2e test); 26.45 (delete the `requires-kvm` tag) merged 2026-10-18 0119ca40 (Gemini 3.8 Flash via foreman) |
| 22 | [Request cancellation (Ctrl+C, EINTR)](phases/22-cancellation.md) | done 2026-10-08 (87b35a0: option (b) checkpoints + session loop; `timeout -s INT 1 ls` on 20k entries 0.8 s instead of 14-20 s; kernel-blocked syscalls uninterruptible until coroutines/io_uring, documented); 22.5 merged 2026-10-18 fef4eb77 (interruption points on the request paths, InterruptBound in the model) |
| 13 | [Connected backing fds](phases/13-connected-backing-fds.md) | 13.1-13.3 built 2026-10-09 (lane-2, four commits, ident.tla extended); freeze conflict resolved by 13.4's experiment: connectable handles (AT_HANDLE_CONNECTABLE, 6.13+, EINVAL fallback to the plain handle on 6.9-6.12) give connected fds without freeze protection; built 2026-10-09 (four commits, fault_freeze_test unchanged and green on ext4/xfs/btrfs, a kernel-behaviour guard test); Opus review: another round (identity weakened for objects without a generation or birth time, TLC-verified; the guard test uses a timer; the diagnostics benefit holds only for fstype=none); SHELVED 2026-10-09 (russ): branches kept in lane-2, the identity TLC configuration that found the hole merged on its own via 12.12a; revisit as 13.5 (O_PATH-then-handle open) when a kernel with the `__d_obtain_alias` connected-alias preference ships, russ's design note in the phase file |
| 14 | [Identity from the backing filesystem](phases/14-identity-from-backing-fs.md) | in progress (14.1 to 14.5 done 2026-12-27, aa4560958) |
| 15 | [The `mount.dcfs` wrapper](phases/15-mount-dcfs-wrapper.md) | 15.0 man page done 2026-10-07; 15.1 + 15.2 merged 2026-10-09 106e16e (mount.dcfs with argv dispatch, dcfs. option split, private-namespace capture via open_tree, own daemonisation with readiness after INIT, syslog sink behind absl, exit 1/32/native, --source gone; three review rounds; util-linux paths untested until 15.6's guest); 15.6 systemd guest merged 2026-10-09 4fd3136 (Debian 13 cloud image pinned, systemd PID 1, fstab/mount -a/units/remount/journald asserted; found the restart race 15.6b and that mount(8) resolves UUID= before the helper); 15.6b merged 2026-10-10 461fc6a (umount.fuse.dcfs default and umount.fuse opt-in, the daemon's per-mount lock with a blocking wait and re-check, fusectl decides whether to wait, busy_timeout gone, the sleep/timer family banned, the sleep allowlist, style.md's no-timers rule; two Opus rounds); 15.5 fsck.dcfs, 15.8 allow_other always on, 15.9 the directory form is `dcfs.fstype=bind` (none refused, the clone capture gone) merged 2026-10-10 31e795c (fsck(8) statuses, the systemd guest checks passno 2 at boot, both deployment shapes asserted); 15.6d kernel: synchronous FUSE_DESTROY for plain mounts (the helper becomes the fallback) added 2026-10-10 to notes/kernel-patches.md, the list of kernel patches we want; 15.6c merged 2026-10-10 ddadd31 (Bazel's downloader prefers IPv4; mirrors for the Debian image; the fetch that broke CI run 38009667624 proven through Bazel); 15.7 docs merged 2026-10-09 50fee50 (README fstab/remount/logging/operations/log-message table, design.md wrapper and daemonization, packaging/ removed, dcfs.8 extended; nine systemd/util-linux statements for 15.6 to assert, listed in the phase file); 15.5 refined 2026-10-09 (fsck.dcfs for fstab's sixth field: delegates the backing's fsck, checks and rebuilds the cache, fsck(8) statuses) and 15.8 allow_other always on and refused in fstab (russ, 2026-10-09), both after 15.6b; 15.12 done 2026-10-11 e73edcb (NFS bind-export restart order, held-descriptor reading past client readahead hitting disk, runbook order updated); 15.11 done 2026-10-11 95dafad (native-type namespace capture and dcfs.fstype deleted, backing_capture removed, pre-mounted directory/bind model retained, docs/tests updated); 15.11c repair merged 2026-10-16 c0d1442 (the systemd guest fixture fixed for the bind form, the options test and the capture's leftovers deleted, fsck on bind lines documented as verified with a positive control, an NFS refusal test); 15.3 identity/cache path next (Opus); 15.4 stubs after Phase 14 |
| 16 | [Reject case-insensitive and encrypted directories](phases/16-reject-casefold-and-encrypted-dirs.md) | done 2026-12-28 (stubs below SOURCE, a failed mount as SOURCE; `refused_directories_test`) |
| 17 | [xfstests subset](phases/17-xfstests-subset.md) | 17.2e merged 2026-10-18 26bf55c1 (killpriv V2: the kernel's FUSE verdict obeyed for truncate both ways, one removal for fallocate and copy_file_range, /proc only after file capabilities go, startup refusal without CAP_FSETID or outside the init user namespace, CapabilitySet, caller_capabilities_test, kernel_facts cases for every relied-on kernel behaviour); 17.6 (tests pinning O_DIRECT and inotify behaviour) merged 2026-10-18 db922fd8 (kernel_facts_test on ext4, xfs and btrfs; btrfs falls back to buffered I/O for misaligned O_DIRECT where ext4 and xfs return EINVAL, and dcfs matches each); 17.1 merged 2026-10-10 5ea0719; 17.3 done 2026-10-11 313bff6 (the slowness investigated; side-by-side cost accounting via xfstests_costs.py showed daemon CPU accounts for 80-98% of extra latency, architectural design bottleneck from single-threaded loop and per-op SQLite transactions, notes/slowness-17.3.md, xfstests.slow updated); 17.2 done 2026-10-11 bc010b9 (setgid dropped on unprivileged writes via AsCaller, generic/683-685 passed); 17.2b merged 2026-10-17 1ed1280 (setgid through passthrough and a non-owner's write; 17.2c, 17.2d leads queued); 17.4 spike scheduled (in-daemon CPU breakdown under serial metadata storms) |
| 18 | [Disk quota (EDQUOT)](phases/18-disk-quota-edquot.md) | covered: `caller_capabilities_test` compares EDQUOT with the backing (checked 2026-12-28) |
| 19 | [Soak test (manual)](phases/19-soak-test.md) | dropped (russ, 2026-12-27: "drop this") |
| 20 | [Statistics](phases/20-statistics.md) | done as built 2026-12-27 (`dcfs stats`, for spin-ups; the phase file says what was not built) |
| 21 | [Real-hardware checks](phases/21-real-hardware-checks.md) (russ, manual) | 21.2 dropped (russ, 2026-12-27: "drop this"); 21.1 after 11; runbook written 2026-10-11 (notes/trial-runbook-2026-10-11.md), russ to run it after an HWE kernel boot; first run 2026-10-11 on the production server (russ's agent): standby held under metadata work, a read woke the disk; NFS client leg in progress (notes/trial-2026-10-11.md); client leg done 2026-10-11: 175k files listed over NFS with the disk asleep, one read woke it; the restart-under-NFS finding is 15.12; 21.1 verdict 2026-10-11: success (russ) |

Execution started 2026-10-05 (wave 1).

**Cut line.** The trial point after Phase 11 is the first time dcfs is
worth trying on real hardware (a spare disk, nothing precious): by then
it runs on a stock kernel with pinned tools, the cache permissions are
fixed, coverage is near 100% under ASan and UBSan, file names are
handled as bytes, the idle test proves no background disk I/O, and the
crash, power-loss and failure tests pass. Deployment on a server with
precious data waits for every correctness phase (russ, 2026-12-16). The
soak test and the final hardware check (Phase 21.2), which it also waited
for, are dropped, and dcfs is deployed on one disk of the server (russ,
2026-12-27).

## Milestones (russ, 2026-10-17: "Agreed with your milestones")

Revision approved by russ, 2026-10-24 ("Yes"); evidence is the
[inventory](notes/plan-inventory-2026-10-24.md), updated by main history
through `3f1350dc`. Infrastructure has no separate cap: rank it by what it
buys, alongside product work. This is an order, not a calendar schedule:

1. Found protocol defects: 24.5 (merged), 24.9, 24.11, 24.10, 24.8,
   24.7, then 24.2's merge with its fast tier green.
2. H fixes that stop waste or blocked work: 25.162 (merged), 25.166
   (F104), 25.167 (F105), 25.168 (F87), 25.129 (merged), 25.169
   (F101), 25.161. Skip merged work, not its still-open follow-ups.
3. Q, starting with 25.160's source-built C++ tools, then 25.147's
   rewrite runner. Wide conversions wait for that runner.
4. M1's model and durability work: 12.16a, 25.28d/f/c, 22.7 and the
   rest; then M2, M2.5, M3, M4, M5.

Checked 2026-12-28: 1 is done but for the rest of 24.10 (row F3238). 2 is
done, or went with the foreman tooling (deleted 2026-12-10). Of 3, 25.147
was not found and its row, F85, is closed. 4 is done but for 12.16a (row
F4111) and 22.7, which was started that day.

H's 25.164 waits for Q's 25.160, 25.147, 25.144, 25.145 and 25.146.
Build no new Python-specific check machinery meanwhile (F108).

| | Milestone | Steps | Done when |
|---|---|---|---|
| M0 | Gates | Gate steps already merged (inventory section 1), plus 24.2: minimum kernel 6.12, after its bug chain | the merged gates remain in place and 24.2 is merged with its fast tier green |
| H | Harness | Done since 2026-10-17: 25.69, 25.70, 25.99c, 25.106, 25.109, 25.110, 25.111, 25.117a-e, 25.118, 25.119, 25.119b, 25.123-25.128, 25.130, 25.140, 25.142, 25.148, 25.115; also merged 25.108, 25.129, 25.134, 25.162. Open: 25.161, 25.161a, 25.164, 25.165, 25.166 (F104), 25.167 (F105), 25.168 (F87/F111/F118), 25.169 (F101), 25.120 (F56), F66, F68, 25.133, 25.112, 25.121, 25.122; remaining harness follow-ups stay ranked by benefit; 25.163 was dropped (russ, 2026-12-28) | every open step listed is merged |
| Q | Quality bumpers | 25.160a-h (25.160 survey merged), then 25.147 first; then 25.143, 25.144, 25.145, 25.146, 25.103 sweep slices; moved from M0: 25.27a-d including 25.27a-IR, 25.72 (including 25.72f), 25.77, 25.78, 25.79 (survey merged; remaining investigation open), 25.39b, 25.44, 25.81, 25.57b; also 25.107, 25.131, 25.105, 25.149 (low priority). Other former M0 quality work still requiring closure: 25.68 remainder, 25.73 remainder, 25.75, 25.76, 25.45 item 1, 12.13c/b, 12.29, 25.66, 25.113, 25.114, 25.116, 26.46/47 remainder; 25.141 was dropped (russ, 2026-12-28) | every step listed is merged; 25.39b and 25.107 share one mutation gate, not two |
| M1 | Gaps proved, then closed | 24.4 (done), 24.5 (merged 3b082c60), 24.6 (done), 24.7-24.11 (24.11 absorbs 25.10a); 25.132; 25.28b, 22.5, 17.2e (done), 12.24, then in this order: 12.16a, 25.10b/c (25.10a merged into 24.11), 12.19, 12.21, 12.20a/b, 17.2f and 17.2g, 25.28d, 25.28f, 25.28c, 26.40a/b/c, 22.7a to e, 25.28e (after 25.28d), 26.39, 23.19, 25.65 (not soon, russ 2026-10-19) | every user-visible promise in the README has a test and, where it is the protocol, a model property; the expected-red configs are all retired into the model (none left on main) |
| M2 | CI you can trust | 26.41 and 26.43 (load-agnostic to zero, russ 2026-10-18; holds 26.36's follow-ups and the write_test_ext4 budget; split by item), 25.41 (approved 2026-10-19) and the type chain: 25.42, 25.35, 25.36, 25.37, 25.38 (module by module, about 800 lines per round), 25.39c/d, 25.46a/b/c, 12.26, 12.27 rest, 12.16b, 7.6b, the shell ports (boot.sh first), the 5.x hygiene steps, 17.5, 25.40 (support FUSE_STATX, russ 2026-10-17), 26.42 (warn about FUSE request timeouts at start, russ 2026-10-18) | main stays green through normal merges with no budget re-measure |
| M2.5 | In-memory cache (the database on tmpfs) | 27.1, 27.2 | the guest suites pass with the cache on tmpfs, restart and reboot behave as documented, and the kernel-cache interplay is measured and decided |
| M3 | Daily driver on russ's file server | 15.12 (done); 23.13 superseded by F1346 (the clone of SOURCE, done 2026-12-16); the 2026-12-16 deployment audit's rows: F1548 (his setup under systemd, done), F1549 (unbound subvolumes, pins for dcfs's lifetime), F1550 (done), F1551 (the runbook, done), F1555 (a writer held at stop); F1547 dropped by russ; 26.38; 21.2 was dropped (russ, 2026-12-27) | two weeks serving the media pool unattended, with the disks' sleep time shown (needs 25.28c and 25.28f); record spin-ups and backing lookups per workload (per-name lookups need 22.7) |
| M4 | Release candidate | 16, 18, 14.10b (moved here), 24.3 (kernel facts against the latest kernel, russ 2026-10-23), the xfstests target, the coverage target, man page and README, packaging | a fresh machine installs, mounts and survives the README's documented failures from the docs alone |
| M5 | Ship | done: "M5 is done. dcfs is deployed on one disk on my server" (russ, 2026-12-27); 19 and 21.2 were dropped the same day | dcfs is deployed |

The priority order above supersedes the old M0-first dispatch sequence.
Independent work can run alongside it; what russ's real use teaches steers
what follows. Phase entries retain the scope and prerequisites.

## Queue (russ, 2026-10-19: "Yes I approve proposal 2 as a whole.")

**Follow-up rows** (`followups/`) are the list of open work that is kept
up. They have no order of their own: `ranking.tsv`, which gave one, was
deleted on 2026-12-28, when one of its 14 rows (F1247) was still open.

**Current dispatch order:** use the numbered priority list above the
milestone table, not the former M0 detail index below. Completed records
are closed: 25.33b including waitexit (`486772f`, `88b30933`), 25.51
(`64eadc13` and predecessors), 12.25 (`58db2da6`) and 25.63
(`58886186`). 25.39b supplies the Bazel mutation target; 25.107 supplies
pre-merge survivor disposition and evidence, sharing that one gate.

[problems.md](problems.md) groups the rows that were open on 2026-10-30
under ten problems. It is history: about 47 of its 149 rows are still open.

This supersedes the 2026-10-11 queue (russ: "I agree with you. Change the
schedule."; its trial, budget, slowness and atomicity items are done or moved
below). New phases stay frozen. russ added: foreman single mode and delegating
down come first, "since we'll want to use that to save tokens thereafter";
25.27 is maximalist and C++ only. 25.48 and 25.49 are done (2026-10-19);
25.52 is done (2026-10-19, 81299351..d82f8168); 25.53 is done (2026-10-19,
75f49e8b..4d25bdb5); 25.54 is done (2026-10-19, 05008e7f); 25.57 is next
(25.55 is folded into 25.57), then 25.45 items 4-6; 25.50 is done
(2026-10-19, cef83075..626595ad). Each entry: step, why here,
prerequisites. Two lanes: P is protocol and model, T is tooling and
tests; "red" is an expected-failing proof, "green" the step that closes it.
Reviews follow `process.md` `rule-reviewed-slices`.

### Former M0 detail index (not a dispatch queue)

These numbered details retain the old scope and dependency explanations.
Their old M0 labels and reset-time dispatch instructions are historical,
not current priority. Their statuses were checked against `main` on
2026-12-28. The milestone table and priority order above govern: agent work is
H, unmerged quality work is Q, and 24.4-24.11 are M1.

0. 5.18 virtio-scsi for the systemd guest's disks (russ, 2026-10-19: "I
   agree. Add virtio-scsi."): done 2026-10-19 (37c2990a..9957121c; CI
   coverage green). 5.19 (`run-qemu.sh` `[:` error, orchestrator's proposal)
   is done in phase 5 (c5162181, 2026-10-19).
0a. 25.111 quota percent per merged step, scored weekly (cloud session
    "dircachefs credit spend optimization", clerk batch 64, 2026-10-24):
    extends 25.70's `harness_report.py`; after 25.70. Owner not yet
    assigned. Done 2026-10-24 (20c9a64c3).
0b. 25.112 foreman has a worker commit and hand the rest to a fresh slice
    past a ledger-cited threshold (same cloud session, clerk batch 64,
    2026-10-24). Not built: the foreman tooling was deleted 2026-12-10
    (2a6339689).
0c. 25.113 standard-library hardening in test builds, not production
    (russ, 2026-10-24: "Also agreed to add standard-library hardening in test
    builds"). Done 2026-12-27 in the asan, ubsan and msan builds; the plain
    test build has none.
0d. 25.114 lifetime annotations and dangling checks (russ, 2026-10-24: "also
    adding lifetime annotations"). Row F4102 has it now (clang 23's lifetime
    analysis).
0e. 25.116 parse, don't validate: inventory the input boundaries, then convert
    them in slices of about 800 lines (russ, 2026-10-24: "I like your fourth
    measure of parse, don't validate. Let's get that one in too."). Queued.
0f. 25.117 model choice by expected cost (russ approved 2026-10-24: "queue
    the cost model"; F51): slices a and b merged 2026-10-24 (fc20e2ca) and
    slice d merged (454a2d56, the dashboard's cost-model section russ asked
    for); slice c (routing by expected cost in `model_chain.py pick`) next —
    its dependency 25.124 (F8) merged 2026-10-24 — then slice e, the fix
    slice for the post-merge shadow findings. Done 2026-10-24 (slice c
    29fc5d12f, slice e 103446160); the foreman tooling was deleted 2026-12-10
    (2a6339689).
0g. 25.120 the foreman review path (the routing survey's recommendations
    2, 4 and 7; F52 decided, F56): dispatched as foreman 25.120 in
    lanes/lane-1 on Go; the Go week ran out mid-run 2026-10-24, so it
    reruns at the Go reset Sun 2026-10-25 17:00 PDT (F73). Not built: the
    foreman tooling was deleted 2026-12-10 (2a6339689).
0h. 25.121 and 25.122 from the perf spike (russ asked for the spike):
    25.121, at the head of the tooling work (before 11g's 25.72-25.74),
    caps concurrent Bazel builds host-wide and shares the repository cache
    and extracted toolchain; 25.122 (corrected 2026-10-24: test_first.cc
    already selects targets, so Bazel's cache already skips the rest in a
    warm lane) runs only the changed test targets at --first. Tests first.
    Not built: 25.122's test-first proof was deleted 2026-12-14 (52fd8222b), and
    builds run at BuildBuddy, not on one host as in 25.121.
1. 25.48 foreman single mode: cheaper labour from the first day; no
   prerequisite. Done 2026-10-19 (fa037f4a..1565b72d).
2. 25.49 items 2-4: done 2026-10-19 (1887e3ea..fe4f9953): subagents
   delegate down and a measured claim.
2a. 25.52 mechanical test-first evidence (orchestrator's proposal, 2026-10-19,
    not russ's words): the merge tool checks that each slice's tests fail at
    its first commit and pass at its last; after 25.49 items 2-4. Done
    2026-10-19 (81299351..d82f8168).
2b. 25.53 one run-a-program helper (orchestrator's proposal, 2026-10-19, not
    russ's words): `dcfs/fsck.cc` and `tools/process_runner` share one
    fork, exec, read-all and wait helper that returns Status, removing the
    duplicate 25.52's review found; the reinvented-helper class the backlog
    analysis named as the main leak. After 25.52 merges. Done 2026-10-19
    (75f49e8b..4d25bdb5).
2c. 25.54 dashboard upload survives a denied asset (orchestrator's proposal,
    2026-10-19, not russ's words): a denial stops further uploads, but the
    datasets whose assets succeeded are still batch-written and marked
    uploaded, and the denied ones are reported. Done 2026-10-19 (05008e7f,
    by Gemini via foreman; orchestrator review, no findings).
2c1. 25.59 `plan.json` in `dashboard_lanes.py`'s `DATASETS` (orchestrator's
    proposal, 2026-10-19, not russ's words): the step-order dataset never
    reached the dashboard. After 25.54's position; none. Done 2026-10-23
    (743dd51d8).
2d. 25.55 non-backing fds read door-free (orchestrator's proposal, 2026-10-19,
    not russ's words): the 25.53 review's question. Folded into 25.57
    (2f); do not start it on its own.
2e. 25.56 refusal tests for `qemu_test.bzl` (orchestrator's proposal,
    2026-10-19, not russ's words): each `fail(...)` gets an analysis test,
    found by the 5.18 review. Done 2026-10-19 (afe0b169..5420d7c4).
2f. 25.57 the door moves to `backing::` (russ, 2026-10-19; supersedes 25.55):
    the door-guarded wrappers become CamelCase `backing::` functions in
    `dcfs/backing.h`, the thin `syscalls::` wrappers own the man-page names
    (`read_own` becomes `read`), and the enforcement is retargeted with a
    shrink-only allowlist for dcfs's own fds. Before 25.41. Done 2026-10-23
    (8a4a5c940); the door itself went 2026-12-17 (4be1e8205).
2e1. 25.58 (done 2026-10-19, 57bb615e..99fdde5c) CamelCase function names
    enforced (orchestrator's proposal, 2026-10-19, not russ's words):
    `readability-identifier-naming` gets the
    options `docs/style.md` `rule-function-names` needs, the syscall-wrapper
    exception is mechanical, and existing violations are fixed or
    shrink-only allowlisted. Before 25.57, so its renames land under
    enforcement. Merged.
2e2. 25.60 `test_first_tool` counts matcher fixtures as tests (orchestrator's
    proposal, 2026-10-19, not russ's words): before 25.57, whose slices touch
    matcher fixtures; 25.52. Done 2026-10-23 (bdf2467a4).
2e3. 25.62 files that change only by russ's ruling (russ approved 2026-10-19:
    "ok", to the orchestrator's proposal): a `process.md` rule listing the
    russ-gated files, starting with `tools/approved_macros.txt`, and a merge
    gate that fails a branch touching one unless the merge record cites his
    approval with date and quote. After 25.58 (which creates the file).
    Done 2026-10-23 (83ed6d874).
2e4. 25.61 the style guide as a directory of rule files (russ, 2026-10-19:
    "Approved, with your suggestion to split it into three slices."): one file
    per rule with front matter, every index generated from it (authors', one
    per reviewer kind, the mechanized table); three slices. Next to 25.47,
    which it serves; after 25.58. Done 2026-10-23 (846d22b59, 3ec60112b,
    1c1524b00, 04f1c69d1).
2g. 26.46 CI triage of the umount-helper tests under host load (russ,
    2026-10-21; clerk batch 60): a timing wait or a real race in releasing a
    crashed instance's cache lock; test first. First in M0 after the Fri
    2026-10-23 reset. Owner dcfs-investigator, escalating to dcfs-protocol.
    Done 2026-10-23 (c5ad3185f).
2g1. 12.30 a crash releases its locks in any order (26.46's idea 1; russ,
    2026-10-21: agreed to ideas 1, 2 and 3; clerk batch 61): the crash model
    releases each lock in its own step; the 26.46 gap must fail TLC on today's
    design first. Before or with the 26.46 fix. Owner dcfs-protocol. Done
    2026-10-22 (24a60268d, 52a3a84be).
2g2. 26.47 the other load-dependent `mount_dcfs_test` failures
    (`daemon-late-failure-reported`, `refuses-sync-interval-inf`,
    `daemon-logs-to-syslog`; clerk batch 61): find the event each waits for;
    no load, no time bound (`rule-load-agnostic-tests`). Owner
    dcfs-investigator. Queued.
2h. 12.25 TLC resource declarations: done (`58db2da6`); the seven TLC
    timeouts prompted it. No remaining queue job.
3. 25.50 done (cef83075..626595ad); 25.51 done (`64eadc13` and
   predecessors), repo_shape CLI parity. No remaining queue job.
4. 25.45 items 4-6: step numbers in comments, const locals, bazel pipes leave
   the reviewers' lists; none.
5. 12.27 items 1-3: three SANY checks gate every later model edit; none. Done
    2026-10-23 (72a405b1c).
6. 25.39a diff coverage, then 25.39b mutation gate: "is it tested" leaves
   review; none.
7. 24.2 minimum kernel 6.12 (Alpine v3.22, Debian 6.12 headers kept, no
   genrule): later tests are written on the floor kernel and budgets are
   re-baselined once; not before Thursday 2026-10-22.
8. 25.45 item 1 kernel-citation checker, pinned to the test kernel's tarball:
   the largest mechanizable fact class; after 24.2.
9. 25.47 the three review passes, scoped style check (items 3, 13), spend
   metric and medium-effort trial (items 10, 12): smaller, cheaper rounds;
   25.49d.
10. 25.44 rule and doc corrections, the style.md and process.md split: shorter
    standing context; after items 8 and 9, rules index merged.
10a. 25.67 pre-tool-use hooks enforce process rules (russ approved
    2026-10-20; clerk batch 56): refuse `pkill -f`/`pgrep -f` self-matches,
    a lane agent's Bazel run from the main checkout, `bazel run` with
    `--config=fast`, `git reset --hard` on a dirty tree; each refusal cites
    its anchor. Polling loops and `sg docker` are not refused. Test first.
    First after the Claude reset of Fri 2026-10-23, after 25.63 and 25.64.
    Owner not yet assigned. Done 2026-10-23 (405570a87).
11. (Now right after 25.58, 25.63 and 25.64, russ 2026-10-19.) 25.27-0
    prior art, then 25.27a AST engine, 25.27a-IR LLVM IR similarity (clerk
    batch 64, russ 2026-10-24: "Agreed to LLVM IR similarity"), 25.27b
    constants, 25.27c parallel types, 25.27d per-diff advisory (C++ only):
    reinvention leaves
    review; 25.48 done 2026-10-19; Gemini pool reset 2026-10-23 20:07 PDT,
    25.32b done.
11a. 12.13c TLA+ mutator on SANY (russ approved 2026-10-20: "Yes"; clerk
    batch 55): survey prior art and SANY's API, then the same operators
    and report shape, tests first; after the Claude reset of Fri
    2026-10-23. Owner dcfs-implementer. Queued.
11b. 12.13b model-mutation survivor sweep (clerk batch 55): every survivor
    killed by a property or config, or entered in `formal/equivalent.txt`
    with its reason; the weekly `mutation-tla` job then fails on an
    unexplained survivor. After 12.13c. Owner dcfs-protocol. Queued.
11b1. 12.29 bounded provers: a spike on Apalache (typecheck, inductive
    invariant, speed against TLC) and ESBMC or CBMC on small C++ functions
    (russ, 2026-10-21: "Yes, agreed"; clerk batch 60). Survey first; output a
    note in `docs/plan/notes/`. Part 2 widened 2026-10-24 (clerk batch 64):
    bounded model checking or bounded exhaustive tests per function; fuzzing
    skipped for now. After 12.13b. Owner dcfs-investigator.
    Done: part 2 is answered (`docs/plan/notes/parser-proof-study-2026-12-23.md`;
    crux-llvm was adopted 2026-12-24), and so is part 1, Apalache
    (`docs/plan/notes/apalache-trial-2026-12-28.md`).
11c. 12.28 TLC output streams to `test.log` (orchestrator's proposal,
    2026-10-20, clerk batch 55; a CI runner hang, see the phase file): tee
    the output while it streams, keeping TLC's exit status. Small tooling.
    Done 2026-10-20 (aeac8fa1).
11d. 25.66 build all C++ with `-fno-exceptions` (russ, 2026-10-20: "I want to
    disable exceptions in C++. There's a compiler flag for it."; clerk batch
    55): one flag for the whole build with a check, third-party builds with
    it, throwing std calls replaced by non-throwing forms, a style rule
    written by the step. After the Claude reset of Fri 2026-10-23. Done
    2026-11-04 (55cac9421).
11e. 25.68 check error messages are remediation prompts (mechanical, Haiku),
    25.69 scheduled cleanup agents after each quota reset (doc gardening,
    unenforced-rule finder, stale plan entries; mechanism by survey), 25.70
    harness measurements generated from the findings and ledger TSVs (clerk
    batch 56; all russ-approved 2026-10-20): after 25.27. Done: 25.68a
    2026-10-20 (1764c63f), 25.69 2026-10-24 (403df1013), 25.70 2026-10-23
    (7ca6555ad).
11e-1. 25.68b rule anchors for the checks that enforce none (clerk batch
    57): after 25.68a (merged 2026-10-20, 1764c63f), before 25.69. Done
    2026-10-23 (1ff95faa2).
11f. 25.71 literature survey of harness engineering: Gemini Flash via
    foreman, Thu 2026-10-22 after 20:07 PDT (in-session cron at 20:23),
    output `docs/plan/notes/harness-survey-2026-10-22.md` (clerk batch 56;
    russ approved 2026-10-20). Done 2026-10-23 (27c8208f, 5e38268f).
11g. 25.72 to 25.74 (clerk batch 58, russ 2026-10-20): 25.72 magic-number
    constants with a source comment, 25.73 the clang-tidy check inventory,
    25.74 `ReadLinkAt` without the `PATH_MAX*4` cap. 25.73 also gets a
    clang-query matcher for googletest tests with no assertion (clerk
    batch 64, 2026-10-24). 25.72 is in progress: the check is on since
    2026-10-23 (eec199ba6), and 59 rows of its list are left. 25.73's inventory
    done 2026-10-24 (9d0768417, a9991222a), 25.74 done 2026-10-23 (bb0f6a103);
    the matcher is queued.
11h. 25.77 first, then 25.75, 25.76 and 25.78, after 25.72 to 25.74 (clerk
    batch 58, M0 tooling, russ 2026-10-20: "OK to doing 1-3"). Queued.
11i. 25.79 kernel analysis tools spike, after 25.75 to 25.78 (russ
    2026-10-20: "OK"; widened twice the same day, parts 1 and 2 with the LKL
    rebase measurement; part 3, whole-system deterministic simulation
    including the kernel, added 2026-10-21 in clerk batch 60). Owner
    dcfs-investigator. Survey merged `1442c9d0`; remaining scope is Q.
11j. 25.115 catalogue of helpers, generated from the headers with the clang
    AST, with `search` before write and a token-budgeted selection for briefs
    (russ, 2026-10-24: "let's generate a catalogue of helpers"; clerk batch
    64). Built 2026-12-28 as `//tools/helpers`, without the selection for
    briefs, which no program writes any more.
12. 12.25 moved to item 2h (clerk batch 60, 2026-10-21).
12a. 25.82 `repo_shape` checks untracked files as well as the index (clerk
    batch 61, 2026-10-21): a new file that breaks a rule fails before commit,
    or the gap is documented. After 25.81. Owner dcfs-implementer. Done
    2026-10-23 (2669c40f4).

M1 block 1, prove the gaps (lane P unless marked). Checked 2026-12-28: open
are 13 (row F4111), 15 (12.21, row F4030), 16 (row F4112), item 1 of 12.26 in
17, and 23 (started that day). 14, 18, 19 and 22 are done, 21 is mostly done,
24 was superseded by F1346, and 20 is covered in part (row F4066):

13. 12.16a rename slice a1 with the red `atomicity_eagain` config in
    `formal/limitations/`, then a2, a3: the atomicity proof comes before the
    change; the SibylFS Lem reading pin.
14. 25.10a merged into 24.11 (same three retry loops; model first).
    25.10b xattr size once: done (`93a8d9a9`, `ce12c57b`).
15. 12.21 model environment register and abstraction-map check (red for
    `PopulateRead`): trace validation; 25.10c marks one row.
16. 12.19 pinned non-guarantees: 25.28b done; before 25.28f.
17. 12.26 items 1-4 (T): SYMMETRY and hot operators; 12.25; run between model
    edits, not interleaved with 12.20a or 22.7a.
18. 12.20a kernel caches in the model, two red cases, the `open_by_handle_at`
    differential first: 12.16a, 12.27 items 1-3, 24.2.
19. 17.2f native-oracle cross product (T, tests only), then 17.2g-test
    (expected red): 17.2e done.
20. 25.46a, 25.46b, 25.46c audit, recording FUSE server, entry-point table
    (T): none; feed 12.27 items 11-12 and 23.19.
21. 26.41 items 6, 1c, 1, 2 (T): exact counts and slope tests, the readdir
    slope red for 22.7; 24.2 first.
22. 25.28d, 25.28f.1 measurement, 25.28f, 25.28c model and tests (red): 25.28b
    done; 12.19.
23. 22.7a model and red tests: 12.20a, 12.21, 12.19, 26.41 slope tests.
24. 23.13a acceptance test, reconcile model, known-bug (red): 25.34 done; runs
    beside 23 (separate model files).

M1 block 2, close the gaps (green). Checked 2026-12-28: open are 28b, 29
and 32, all started that day. 28 and 28a were superseded by F1346, and 31 and
33 are done or documented limits:

25. 25.28d code, 25.28f code, 25.28c code, in that order: their model halves
    (22). Done: 25.28d 2026-12-18 (8515bd5ff), 25.28f and 25.28c
    2026-12-24 (9b5f41e2b).
26. 25.10c signalfd, before 25.28c code (they share `SessionLoop`): 24.11
    (25.10a merged into it). Done 2026-12-19 (58a3278a3).
27. 12.20b `FUSE_EXPIRE_ONLY`, then 26.40a, 26.40b, 26.40c: 12.20a. 26.40a to
    26.40c done 2026-12-19 (d4c94ccf5): names no longer expire.
28. 23.13b reconcile and refusal removal: 23.13a; M3's prerequisites land here.
28a. 23.13c docs: 23.13a.
28b. 26.38 (filler): 23.13a.
29. 22.7b to 22.7e: 22.7a, 24.11 (formerly 25.10a), 25.10c.
30. 26.39: 25.10c, 25.28c. Done 2026-12-19 (f6524193f).
31. 25.28e durable cache for O_SYNC and O_DSYNC opens: 25.28d.
32. 23.19-test (red) then 23.19 fix: 25.46 inventory and fixture.
33. 17.2g design and fix (protocol): 17.2f, 17.2g-test.

M2 (lane T may start item 34 as soon as 25.41 is scheduled, in small commits,
one library at a time; pause it during 22.7 if conflicts bite). Checked
2026-12-28: 34 and 35 are row F3258 (25.42 is done in substance), 38 is row
F4114, 39 is row F4111, 41 is done, and 42 is mostly done. 36 is not done,
and row F830 took over a part of 37. Of 40, the CI steps
5.6 to 5.12 were overtaken by the new CI, 17.5 is row F4115, 25.40 is row
F3134, 26.42 was started that day, and 5.17 and 7.6b are not done:

34. 25.41 dependency injection (approved 2026-10-19; one `Syscalls`
    interface, `RealSyscalls` and delegating test fakes), by module: 25.42 and
    the chain wait for it; 25.57.
35. 25.42 pidfds, then 25.35, 25.36, 25.37, 25.38, one module per commit:
    25.41 (25.42 before 25.36).
36. 25.39c style-rule inventory, 25.39d "no production caller": 25.38.
37. 26.43 load-agnostic to zero, by item after an investigation: 26.41 item 6,
    25.28c, 25.28f.
38. 12.27 items 4-10 (7-8 after 12.26 SYMMETRY, 11-12 after 25.46b): items
    1-3.
39. 12.16b trace checker, SibylFS agreement (pins stay while used): 12.16a,
    12.18b (done), 12.20a, 22.7.
40. 5.15, 5.16 (shrinks after 26.41 item 5), 5.17, 5.6, 5.10, 5.7, 5.12, 5.8,
    5.9, 5.11, 5.14, 7.6b, 25.33b, 17.5, 25.40, 26.42: hygiene, speed; check
    each step's status first. 25.33b is done (`486772f`, `88b30933`),
    including waitexit; no remaining queue job.
41. 12.26 item 5 (split `dcfs.tla`): items 1-4 and 22.7.
42. 6.6 tree-reading tests become cacheable (russ, 2026-10-21: "Agreed";
    clerk batch 60; low urgency): `repo_shape_self_check_test` declares its
    docs as data, and the three tree-wide tests read the tree through an
    input Bazel can see, after a survey. After 25.68a (merged). Queued.

Later: 12.23 after M1, 12.22 after M3, 14.10b in M4. Backlog after M3, low
priority (russ, 2026-10-21: "Let's fix it, but late. It's not important."):
7.10, sanitizer runtime tests carry their configuration through a Bazel
transition (clerk batch 60).

Parked from the 2026-10-11 queue, in no order (to be scheduled by what
real use teaches):
   15.11 (delete the native-type capture; 12.17 goes with it) once the
   trial has run on the bind form; the style backlog (25.9 audit, 25.11,
   25.13, 25.16, 25.20, 25.24, 25.25), 26.18 (e2e oracles in C++), 26.23
   (blocked-task diagnostics), 15.10 (fusectl in the remounting guests),
   12.11b/c, 12.15,
   17.2 (setgid), 17.1b/c, 11.7's remainder, 11.3c, 7.3, 7.6b, 7.7,
   26.14b, 15.12 (done 2026-10-11, e73edcb: README, QEMU bind shape, held-descriptor test, runbook order),
   14.9 (a database epoch in the nodeid, the handle corpus test:
   the NFS handle as a compatibility surface; before the first release), 26.25 (the ACE
   dropahead window on xfs), 26.27 (merged profdata
   to the host so the gate can count regions). The kernel patches (notes/kernel-patches.md) go last of all,
   after everything else is done (russ, 2026-10-11: their timelines are so
   long that our order adds nothing); the two kernel bug mails are
   separate and russ's. The style checks
   keep every new line to the rules meanwhile; the backlog shrinks as
   code is touched for other reasons, not as a campaign.

   Checked 2026-12-28. Done: 15.11 (12.17 went with it), 25.9b, 17.1b, 17.1c,
   17.2f, 17.2g, 7.3 (52fb4a70c), 26.23 (as a sysrq dump), 12.11b and 12.11c
   for the traces of a file, a nodeid and an identity (the rest is row F184),
   and 11.7's oracle of handles (`fault_ace_mixed_test`). Done in part: 25.16
   and 25.24 (the checks are on, with 623 and 65 old findings listed; row
   F4134), 7.7 (`misc-include-cleaner` is on; `layering_check` for `dcfs/` was
   started on 2026-12-28), 26.18 (15
   guest scripts are left), 14.9 (handles are tested over an upgrade; the
   epoch was replaced), 25.13 (its comment check is on; russ dropped the rest).
   Overtaken:
   15.10 (dcfs never unmounts), 11.3c (the fault scripts switch the disk's
   table themselves). Not done: 25.11 (row F176), 25.20 and
   25.25 (row F4135), 7.6b (buildifier was started on 2026-12-28; shfmt and
   shellcheck are dropped), and the row-durability rule of 11.7 (row F4132).
   Dropped by russ on 2026-12-28: 12.15, 26.25, 26.27. Not settled: 26.14b
   (row F4137).

## Open decisions

None. The statistics design (Phase 20) was settled by what was built on
2026-12-27, `dcfs stats`.

## Future work (not scheduled)

Checked 2026-12-28. No longer only future: NFS as SOURCE (rows F1628 and
F3184), any filesystem that keeps the contract of
`notes/backing-contract-2026-12-23.md` (row F3062), a FUSE backing's stacking
depth (row F1445) and the guest shell's port are all in work or have a row.

- **dcfs in front of a network filesystem (NFS, SMB, ...): a supported
  use case for an administrator who can guarantee exclusive access, not
  for russ's own clients** (russ, 2026-10-11). He considered it for his
  NFS clients and withdrew because he cannot guarantee that nothing else
  writes behind dcfs there, which the write-through protocol requires;
  the server-side instance already answers those clients' attribute
  traffic from its cache. For an administrator who can guarantee it, a
  network backing stays supported (the wrapper's `_netdev`/network-type
  handling, the README's text on network backings, and the identity work
  for filesystems without stable handles are the places it lives), and
  nothing in the plan may remove it.

- **More backing filesystems.** Phase 14 (Identity from the backing filesystem) supports ext4, xfs and btrfs
  handles. Extending it:
  - The generic encoder `generic_encode_ino32_fh` (fs/libfs.c; types
    `FILEID_INO32_GEN` and `_WITH_PARENT`) is used by ext2, ext4, f2fs, fat,
    jfs, ntfs3, ntfs, squashfs, ufs, affs, befs, jffs2, the SMB client and
    overlayfs; one decoder covers all of them. Each still needs a way to
    open by inode number when uncached (generation 0 accepted, or a
    filesystem-specific lookup like xfs bulkstat) and a device identity
    (FS_IOC_GETFSUUID or an equivalent).
  - Filesystems with their own encoders need one decoder each: gfs2,
    ocfs2, nilfs2, udf, isofs, erofs, ceph, orangefs, tmpfs (mm/shmem.c).
  - NFS does not use inode+generation: the client's handle is the fileid,
    the file type and the server's opaque handle (`nfs_encode_fh`,
    fs/nfs/export.c). Supporting it needs a different identity scheme, e.g.
    a generation derived from the server handle, or dcfs-assigned
    generations kept in the cache (handles then do not survive a wipe).
    FUSE backings are the same case.
  - A FUSE backing that itself uses passthrough needs dcfs's
    `max_stack_depth` raised to stay within the kernel's stacking limit
    (fs/fuse/backing.c).
- **Kernel: passthrough mmap should keep the FUSE file referenced** so
  RELEASE follows `munmap`. Until then dcfs holds an fd per written file
  and reconciles at the last FORGET (Phase 23.6, marked in the code);
  delete that workaround when the kernel change is the minimum.
- **Kernel: a FUSE remap_file_range operation** so FICLONE/FICLONERANGE/
  FIDEDUPERANGE can reach a FUSE server (today the VFS handles them and
  they fail EOPNOTSUPP on every FUSE filesystem; copy_file_range shares
  extents on btrfs/xfs meanwhile).
- **FUSEX, FUSE's next protocol version** (possible direction). The
  proposal on fuse-devel (Miklos Szeredi, 2026-04-29) identifies objects
  by a variable-size id instead of a nodeid, and Luis Henriques's
  LOOKUP_HANDLE work for file-handle-based NFS export is to be rebuilt on
  top of it (LKML thread on russ's kernel patch, 2026-09-29). If it lands,
  dcfs could pass backing file handles through as object ids, replacing
  the inode-number-plus-generation scheme of Phase 14 and its "open by
  inode number" step, and lifting the ext4/xfs/btrfs restriction to any
  filesystem with stable handles. Track it; no work until it is merged.
- **The rest of the guest shell, ported to C++** (russ, 2026-10-17: "we
  can queue the full port as a new phase much later"). 25.34 sets the rule
  (no new shell), the helpers and the port list; scripts port when a step
  would change them substantially. The phase that ports the remainder
  is queued after the trial and the current phases, at the orchestrator's
  choice of when.
- Coroutines over io_uring (the coroutine phase in history.md). io_uring
  is required, with no fallback loop (russ, 2026-10-17: "I'm ok requiring
  io_uring be available"); startup refuses clearly where it is disabled.
  It must keep 26.41's exact work counts possible (russ, 2026-10-17: "if
  we do this we'll need to find another solution when we switch to
  io_uring and coroutines"): concurrency and unbounded retries make
  counts depend on scheduling, so the design keeps an injectable,
  deterministic executor (a fake ring the test steps one completion at a
  time) under which the slope and count scenarios run one request at a
  time, and counts retries separately. It owes
  the cancellation gap Phase 22 left open: a backing syscall already
  blocked in the kernel (a disk spinning up, a hung network backing,
  `syncfs`) cannot be interrupted today, so a FUSE_INTERRUPT waits for it.
  The plan is in `phases/22-cancellation.md` ("Coroutines + io_uring"):
  a per-request token checked at every await, `IORING_OP_ASYNC_CANCEL`
  for in-flight backing I/O. To check then: not every case becomes
  cancellable (there is no io_uring `syncfs`, and work an io-wq worker
  runs in uninterruptible sleep is not cancelled), so the phase lists
  which kernel-blocked calls stay uninterruptible, with a test for each
  that does become cancellable (russ, 2026-10-17: "Make sure it's
  written down to work on later").
- **FUSE over io_uring is part of that overhaul** (russ, 2026-10-18: "we'll
  get to that later. It'll be a major overhaul."). `FUSE_CAP_OVER_IO_URING`
  is deliberately unset today (`dcfs/dir_cache_fs.cc`, the init handler);
  it is not a separate item and is set only with the io_uring phase.
  It is required then, so that phase drops Linux 6.12 and makes 6.18 the
  minimum (russ's choice, 2026-12-27; row F1431).
- **Queued follow-up: FUSE INTERRUPT cancels in-flight backing syscalls**
  (russ, 2026-10-17; queued, after the io_uring phase). The io_uring phase
  is unnumbered, so this follow-up has no step number yet. On
  FUSE_INTERRUPT, cancel the request's in-flight io_uring operation
  (`IORING_OP_ASYNC_CANCEL`), closing the kernel-blocked cancellation gap
  recorded in commit 2dba04c. Notes for the step: a cancel races
  completion, so a cancelled read-only operation replies EINTR (or its
  result, if it completed). A cancelled mutation's backing outcome is
  recorded unknown and left unknown, with no probe (russ, 2026-10-17:
  "Don't cache what the user didn't ask for. Leave it as unknown until the
  user asks again."); the next request that needs it resolves it then. The
  tri-state rule already covers it. The model gains in-flight cancellation
  (an interrupt arriving during a backing syscall), and the timely-interrupt
  bound tightens accordingly. Cite `io_uring_enter(2)` and
  `io_uring_prep_cancel(3)` for the cancel semantics when the step is
  written.
