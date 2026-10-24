# Plan inventory, 2026-10-24

Read-only survey by GPT-6.1 Sol through foreman (run plan-inventory), at
russ's request to revisit the plan; it fed the revision russ approved the
same day. Kept as written; its line references are to the tree of that
afternoon.

## Plan inventory — 2026-10-24

| Finding | Assessment |
|---|---|
| **M0 is not complete** | Several gates have landed, but minimum-kernel testing, clone detection, mutation gating and other substantial work remain. “About a week” is no longer a credible description of its current scope. |
| **The plan needs reconciliation, not wholesale replacement** | Much newer product work closes genuine gaps or unblocks existing milestones. Agent infrastructure has also become a substantial, separately managed programme without a corresponding milestone. |
| **“Not in the milestone table” is not always “unplanned”** | Numerous steps are explicitly assigned to M0 or M2 in the queue but absent from the milestone rows. |
| Two examples need correction | **25.69 is listed in M0.** **26.46 is absent from the milestone row but explicitly first in the post-reset M0 queue.** |
| Status records lag delivery | Phase headings and the queue frequently say “queued” after merge. Conversely, a merged slice does not complete its parent step. |
| Read-only result | Nothing changed. No commands or background jobs were started. |

### Evidence and notation

| Notation | Meaning |
|---|---|
| **D** | Done: an explicit merge/completion record was found. |
| **F** | In flight: includes partial delivery, investigation, prepared implementation or blocked work. The qualification matters. |
| **N** | Not started according to the available plan records; not a claim about unreported work. |
| **P** | Product: dcfs behaviour, tests, formal model, and their build/check tooling. |
| **A** | Agent infrastructure: foreman, routing, quotas, dashboards, agent editing/review machinery. |
| **S** | Process/documentation administration. |
| `R:n` | `docs/plan/README.md:n`. |
| `25:n`, `12:n`, etc. | Line in the corresponding file under `docs/plan/phases/`. |
| `Fnn` | Row ID in `docs/plan/followups.tsv`. |
| `H1`, `H2`, `HG` | Supplemental handoffs: `/home/russ/.cache/dcfs/sub-orchestrator-1.handoff.md`, `sub-orchestrator-2.handoff.md`, `sub-orchestrator-gemini.handoff.md`. These supplied newer records missing from the plan. |
| Size | Survey estimates, not recorded commitments: **small** ≈ one reviewed slice; **medium** ≈ several slices; **large** ≈ a campaign; research and newly discovered correctness gaps remain uncertain. |

## 1. Milestones, their listed steps, and remaining work

### M0 — Gates

The membership below follows **the milestone row**, `R:74`, rather than silently
incorporating every subsequent queue addition.

| Listed step | State | Evidence | What remains / size |
|---|---|---|---|
| 5.18 virtio-scsi systemd guest | D | `37c2990a..9957121c`; `R:106–109` | — |
| 25.48 foreman single mode | D | `fa037f4a..1565b72d`; `R:142–143` | — |
| 25.49 items 2–4, delegate down | D | `1887e3ea..fe4f9953`; `R:144–145` | — |
| 25.56 QEMU-rule refusal tests | D | `afe0b169..5420d7c4`; `R:167–169` | — |
| 25.58 CamelCase enforcement | D | `57bb615e..99fdde5c`; `R:175–181` | — |
| 25.63 carried third-party copies | D | `58886186`; H1:15,59–60 | Phase heading still says queued. |
| 25.64 stale macro allowances | D | `ef722783`; `25:2932–2937` | — |
| 25.67 process hooks | D | `405570a8`; H1:18 | — |
| 25.27-0 clone-detection survey | D | `7dd8d8ea`; HG:19 | — |
| 25.27a AST clone engine | F, blocked/re-scoped | F61; HG:24–25 | JSON implementation rejected; return to in-process clang mechanism. **Large**, now tied to LLVM tooling work. |
| 25.27b constants | N | `R:237–243`; `25:947` onward | Implement after engine. **Medium–large**. |
| 25.27c parallel types | N | Same queue/phase entry | **Medium–large**. |
| 25.27d per-diff advisory | N | Same queue/phase entry | **Medium** after detectors. |
| 25.68 remediation messages | F, partial | `1764c63f`; `25:3362–3366` | Other checker families remain. **Small–medium**. |
| 25.68b missing rule anchors | D | `1ff95faa`; log:5075–5078 | — |
| 25.72 magic-number conversion | F, partial | H1:221–246: a–e merged; f/g paused, h not started; `25:4555–4563` | Production/tests burn-down continues through 25.97c. **Large**. |
| 25.73 clang-tidy inventory | F, mostly delivered | H1:157–162,228: inventory and second slice merged | New assertion-free-test matcher added `25:3508–3513`; no completion found for that addition. **Small–medium** remaining. |
| 25.74 ReadLinkAt cap removal | D | `bb0f6a10`; H1:135 | — |
| 25.77 fake-only coverage | F, survey only confirmed | `197c8d08`, F22; `25:3566–3580` | Build comparison/check, explain fake-only coverage. **Medium–large**. |
| 25.78 constant-mutant explanations | N | `25:3582–3595` | Gate and inventory. **Medium**, potentially larger survivor cleanup. |
| 25.79 kernel-analysis spike | N in available records | `25:3597–3691`; `R:286–290` | Three research parts, including whole-system simulation. **Research-sized**, not a small gate. |
| 25.81 test beside code | N | `25:3789–3822` | Rule, graph check, move waitexit test. **Small–medium**. |
| 25.69 scheduled cleanup agents | D | `7b1cec5a..403df101`; F59 | Cron installed too. **Already an M0 member.** |
| 25.70 generated harness measurements | D | `7ca6555a`; HG:23 | — |
| 25.71 harness literature survey | D | `27c8208f`, fact-check `5e38268f`; `25:3467–3471` | — |
| 25.62 russ-gated files | D | `83ed6d87`; H1:17 | Handoff asks for confirmation of its standing-approval interpretation; implementation merged. |
| 25.60 matcher fixtures count as tests | D | `bdf2467a`; log:5075–5078 | — |
| 25.80 typed descriptors | D, scoped implementation | `f7f67a54` and `825b6696`; H1:172,348–350 | Later holes/redesign are 25.145, not proof this parent never landed. |
| 25.57 backing-door separation | F, partial | `8a4a5c94`; H1:122–124; `25:3247–3256` | Item 4 renames remain as 25.57b; completion not found. **Small–medium**, subject to refactor hold. |
| 25.52 mechanical test-first evidence | D | `81299351..d82f8168`; `R:146–149` | — |
| 25.53 shared process runner | D | `75f49e8b..4d25bdb5`; `R:150–155` | — |
| 25.54 denied dashboard asset | D | `05008e7f`; `R:156–160` | — |
| 25.59 dashboard plan dataset | D | `743dd51d`; log:5075–5078 | — |
| 25.55 own descriptors door-free | F, folded into 25.57 | `R:164–166` | **No independent job**; avoid double-counting its remainder. |
| 25.50 clerk-queue argument refusal | D | `cef83075..626595ad`; `R:213–214` | — |
| 25.51 repo_shape CLI parity | D | `64eadc13` and predecessors; `notes/m0-status-2026-10-23.md:83–87` | README/phase status stale. |
| 25.45 items 4–6 | D | Items 4–5: `1e6fade4`; item 6: `405570a8`; H1:94,18 | — |
| 12.27 items 1–3, spec checks | D, ledger closure stale | `72a405b1`, `4aaaf0cc`; H1:89–91 | Review rows remain open in the ledger; do not mistake that for no merge. |
| 25.39a diff coverage | D | `2f939c38`; H1:98–100 | Fresh merge-time coverage run was explicitly left a proposal. |
| 25.39b mutation merge gate | N in available records | `25:1825–1827`; related newer work 25.107 | **Medium–large**; reconcile overlapping scopes before estimating separately. |
| 24.2 minimum kernel 6.12 | F, blocked | Branch `cc8dbbd2`; F39; H1:174–199,369–373 | Correctness fixes and full tier validation first. **Large/uncertain**, not merely a pin change. |
| 25.45 item 1, kernel citations | N | `25:2279–2292` | Depends on 24.2/source pin. **Medium**. |
| 25.61 generated rule directory/indexes | D | `846d22b5`, `3ec60112`, `1c1524b0`, `04f1c69d`; H1:147–164,212 | Some audience/tag questions remain; F101 exposes a hermeticity defect. |
| 25.47 review procedures/checks | D | a–d: `4497419d`, `0a97ecbf`, `b6dcfaa6`, `34545caf`; H1:105–128 | Handoff explicitly calls complete. |
| 25.44 false documentation claims | F, survey/re-survey only | F21; `25:2199–2264` | Recount current claims, correct docs/checks; old split scope overlaps 25.61. **Medium**. |
| 12.25 TLC resource declarations | D | `58db2da6`; H1:16 | Phase and queue status stale. |

### M1 — Gaps proved, then closed

| Listed step | State | Evidence | Remaining size |
|---|---|---|---|
| 25.28b cache durability cadence | D | `9d6468d3`; `25:1095–1097` | — |
| 22.5 timely interrupts/model | D | `fef4eb77`; `22:182`; `R:48` | — |
| 17.2e KILLPRIV_V2 | D | `26bf55c1`; `17:138`; `R:52` | — |
| 12.24 backing-contract audit | F, partial | Name-limit slice `32ea4ab`, `2552c4a`; `12:920–1051` | Roughly 155 unaudited claims at entry creation, plus atomic truncation, no-overfetch, memory, xattrs and defaults. **Large**. |
| 12.16a refinement model | N in available records | `R:302–304`; `12:606–638,683` onward | Model/interface, red atomicity config and mapping. **Large**. |
| 25.10a daemon retry loops | N under this ID; related 24.11 running | `25:415–419`; F81; H1:369–378 | Reconcile the two jobs; model and deterministic race fixes. **Large**. |
| 25.10b xattr sizing once | D | `93a8d9a9`, `ce12c57b`; `25:420–425` | — |
| 25.10c signalfd | N | `25:426–428` | Session-loop change and signal tests. **Medium**. |
| 12.19 pinned non-guarantees | N | `12:736`; `R:309` | **Medium**. |
| 12.21 environment/abstraction map | N | `12:833`; `R:307–308` | **Large**, proof and enforcement work. |
| 12.20a kernel-cache model | N | `12:752`; `R:312–313` | **Large**. |
| 12.20b FUSE_EXPIRE_ONLY | N | `R:331`; phase 12 cache section | **Medium**, after model. |
| 17.2f native privilege matrix | N | `17:229`; `R:314–315` | **Medium–large**. |
| 17.2g CAP_SYS_RESOURCE exposure | N | `17:259`; `R:339` | Test, design and fix. **Medium–large**. |
| 25.28d cache-fsync poisoning | N | `25:1187`; `R:328–329` | **Medium–large**. |
| 25.28f dirty-directory syncing | N | `25:1243`; `R:320,328` | Measurement, model and code. **Large**; 24.8 feeds its assumptions. |
| 25.28c idle sync timer | N | `25:1326`; `R:328–330` | Model, timerfd/session loop and power-loss tests. **Large**. |
| 26.40a | N | `26:1254`; `R:331` | First stale-kernel-cache fix; **medium**. |
| 26.40b | N | Same | Second cache case; **medium**. |
| 26.40c | N | Same | Remaining cache-policy slice; **medium**, model dependency. |
| 22.7a | N | `22:359`; `R:322–324` | Streaming model and red tests. **Large**. |
| 22.7b | N | `R:335`; phase 22 slice breakdown | Streaming implementation slice. |
| 22.7c | N | Same | Streaming implementation slice. |
| 22.7d | N | Same | Streaming implementation slice. |
| 22.7e | N | Same | Completion/validation slice. **b–e collectively large**. |
| 25.28e O_SYNC/O_DSYNC durability | N | `25:1222`; `R:337` | **Medium**, after poisoning design. |
| 26.39 duration flags/default interval | N | `26:1106`; `R:336` | **Medium**. |
| 23.19 readahead hints | N | `23:1215`; `R:338` | Native differential tests and fix. **Medium**. |
| 25.65 macro-check plugin | N | `25:2953–2979` | Toolchain feasibility, plugin and tests. **Medium–large**; shares LLVM blocker. |

### M2 — CI you can trust

| Listed step | State | Evidence | Remaining size |
|---|---|---|---|
| 26.41 deterministic performance bumpers | F, investigation and query-plan slice done | `bcdcb17`, log:4058; `26:1412–1427` | Exact work counts, slopes, allocations, A/B and old-budget removal. **Large**. |
| 26.43 load-agnostic to zero | N | `26:1434`; `R:350–351` | Remaining timing/sleep/budget inventory. **Large**, partly dependent on M1. |
| 25.41 dependency injection | N | `25:1859`; `R:344–346` | Whole-codebase migration. **Large**. |
| 25.42 pidfds | N | `25:2146`; `R:347–348` | **Medium–large**. |
| 25.35 strong IDs/sentinels | N | `25:1656` | **Large**. |
| 25.36 strong-type scrub | N | `25:1672` | **Large**, module-by-module. |
| 25.37 spans at syscall boundary | N | `25:1681` | **Medium–large**. |
| 25.38 typed libc-like wrappers | F, portions pulled forward | `25:3692–3787`: descriptor returns/DirFd partly delivered by 25.80 | Remaining wrapper/type redesign. **Large**. |
| 25.39c style inventory/checks | N as this step | `25:1828–1829` | Other steps mechanized individual rules, not proof this inventory is complete. **Large**. |
| 25.39d no-production-caller gate | N | `25:1830` | **Medium**. |
| 25.46a audit | N | `25:2324`; `R:316–317` | **Large** collectively. |
| 25.46b recording FUSE server | N | Same | Fixture and native/protocol assertions. |
| 25.46c entry-point table | N | Same | Complete reliance inventory. |
| 12.26 faster model checking | N as a whole | `12:1114`; `R:310–311,359` | 12.25 supplies resource classes; symmetry, operator work and split remain. **Large**. |
| 12.27 remainder | N | `12:1143`; `R:352–353` | Reachability, vacuity, symmetry, mutation, abstraction checks. **Large**. |
| 12.16b trace checker/refinement | N | `R:354–355` | **Large**, depends on M1 model/streaming work. |
| 7.6b pinned format/shell tools | N | `R:37,356–358` | **Medium**. |
| 25.33b message kinds/waitexit | D | `486772f`, `88b30933`; log:4083–4103; `25:3789–3799` | Queue still describes a remainder already delivered. |
| Shell ports, boot.sh first | F, foundation only | 25.34 merged; `R:76,444–448` | Full named port list not complete. **Large**. |
| 5.6 cache bound | N | `5:173–205` | **Medium**. |
| 5.7 shard balance | N | `5:207` | **Medium**. |
| 5.8 style off coverage | N | `5:227` | **Small**. |
| 5.9 split mount tests | N | `5:241` | **Medium**. |
| 5.10 warm sanitizer caches | N | `5:257` | **Medium**. |
| 5.11 shard manifest | N | `5:273` | **Medium**. |
| 5.12 slow-test sharding | N | `5:290` | **Medium–large**. |
| 5.14 OSV covers every pin | N | `5:345` | **Medium**. |
| 5.15 layered guest image | N | `5:368` | **Medium–large**. |
| 5.16 per-test budget inputs | N | `5:387`; `R:356` | **Medium**, scope shrinks after 26.41. |
| 5.17 split dir_cache_fs tests | N | `5:402` | **Large** mechanical/test migration. |
| 17.5 OpenZFS-inspired tests | N | `17:346` | Eight adopted ideas; **large**. |
| 25.40 FUSE_STATX | N | `25:1833–1857` | Support feasibility plus dual-path tests. **Medium–large**. |
| 26.42 FUSE timeout warning | N | `26:1147` | **Small**. |

### M2.5 through M5

| Milestone | Listed step | State | Evidence | Remaining size |
|---|---|---|---|---|
| M2.5 | 27.1 tmpfs cache proof/docs | N | `27:18–24` | Guest matrix, restart/reboot-equivalent tests. **Medium**. |
| M2.5 | 27.2 kernel-cache interplay | N | `27:26–38` | Measure, decide and implement automatic policy. **Medium/research**. |
| M3 | 15.12 NFS restart behaviour | D | `e73edcb`; `R:78`; phase 15:751 | — |
| M3 | 23.13a acceptance/model | N | `23:737–816`; `R:323–324` | **Large collectively**: real deployment layout, warm/cold cache, identity/reconcile. |
| M3 | 23.13b reconcile/refusal removal | N | `R:332` | Core enabling change. |
| M3 | 23.13c docs | N | `R:333` | Small after behaviour settled. |
| M3 | 26.38 administrator-controlled DB permissions | N | `26:1082`; `R:334` | **Small–medium**. |
| M3 | Runbook | F, existing earlier trial runbook | `R:57`; `notes/trial-runbook-2026-10-11.md` | Adapt to current deployment/measurement requirements. **Small–medium**. |
| M3 | Two weeks unattended with measurements | N | `R:78` | **At least two calendar weeks after prerequisites**, plus any fixes. |
| M4 | Phase 16 casefold/encryption rejection | N | phase 16:3–17 | Guest capabilities and boundary tests. **Medium**, kernel support needs resolving. |
| M4 | Phase 18 EDQUOT | N | phase 18:3–7 | Quota fixtures and failure tests. **Medium**. |
| M4 | 14.10b network backings | N | `14:315–358` | Identity/schema/handle changes and NFS testing. **Large**. |
| M4 | 24.3 latest-kernel facts | N | `24:143–171` | Floating-kernel job and failure reporting. **Medium**. |
| M4 | xfstests target | F, baseline exists | `5ea0719`; `17:10`; `R:52` | Release target/subset not numerically defined in milestone. **Unknown remainder**. |
| M4 | coverage target | F, baseline exists | `R:38`; `25:4283–4317` | “Close to 100%” versus complete branch coverage is not reconciled. **Unknown/large**. |
| M4 | man page and README | F, existing docs | `R:51`; milestone `R:79` | Fresh-install/failure-path verification. **Medium**, dependent on finished behaviour. |
| M4 | packaging | N | `R:79` | No sufficiently concrete release/install acceptance breakdown. **Unknown**, likely several slices. |
| M5 | Phase 19 soak | N | phase 19:3–11 | Harness plus hours on each filesystem; defects unbounded. **Medium implementation + elapsed testing**. |
| M5 | 21.2 final hardware check | N | `21:22–25` | Manual target-server check including unclean shutdown. **Manual elapsed work**, not the completed 21.1 trial. |
| M5 | Red CI gates merges | N, explicitly deferred | `R:80`; F72 | Policy transition after ship readiness. |

### Honest remaining size

| Milestone | What is actually left | Size assessment |
|---|---|---|
| **M0** | Compiler-backed clone detection; minimum-kernel correctness/validation; citation and mutation gates; fake-only coverage; magic-number cleanup; research spikes; documentation reconciliation | **Large, multi-week engineering scope**, not a few finishing touches. No defensible completion date from the records. Queue-only additions enlarge it further. |
| **M1** | Most refinement, kernel-cache, durability, streaming and native-differential work | **Very large**: several coupled protocol/model campaigns. Weeks-to-months uncertainty, not one short lane job. |
| **M2** | Broad type/DI migration, deterministic test accounting, CI cache/shard redesign and model checks | **Very large**; much is a codebase-wide migration. Its acceptance also requires **one green week**. |
| **M2.5** | Tests, measurements and policy decisions, not a new database engine | **Medium**; comparatively bounded. |
| **M3** | Required submount support plus durability/streaming prerequisites and operations validation | **Large prerequisite chain + two weeks unattended**. |
| **M4** | Network support, release checks, packaging and undefined numeric targets | **Large and incompletely specified**. |
| **M5** | Soak, final hardware and gating transition | Bounded test activities only **if** they find no defects; calendar allowance cannot be honestly promised. |

## 2. Work since 2026-10-17 absent from milestone rows

“Serves” distinguishes **explicit queue placement** from an inferred
relationship. Closely related slices share a row only where their descriptions
and evidence remain identifiable.

### Earlier additions and queue-only work

| Step | One-line purpose | Class | State / evidence | Milestone served |
|---|---|---|---|---|
| 4.15 | Licence inventory and redistribution obligations | S/product release | D; log:3496–3505 | M4 release support; not explicitly listed |
| 5.13 | Move expensive CI tiers to appropriate schedules | P | D; `288385e7`, `R:35` | M2 hygiene |
| 5.19 | Fix run-qemu numeric comparison error | P | D; `c5162181`, log:4633 | M0 guest-gate support |
| 6.6 | Make tree-reading tests cacheable | P | N; `6:175`; `R:360–363` | **M2 queue-only** |
| 7.9 | Dynamically link release libfuse | P | N; `7:234–249` | M4 release support; parked late |
| 7.10 | Self-configuring sanitizer-test transitions | P | N; `7:251–273` | Backlog after M3 |
| 12.18b | SibylFS differential second oracle | P | D; log:3612–3623 | M1/M2 oracle support |
| 12.13c | Replace text TLA+ mutation with SANY-based mutation | P | N; `12:361` | **M0 queue-only** |
| 12.13b | Kill or explain model-mutation survivors | P | N; `12:381` | **M0 queue-only** |
| 12.28 | Stream TLC output into test.log | P | D; `aeac8fa1`, `R:259–262` | **M0 queue-only** |
| 12.29 | Evaluate bounded provers/exhaustive function checks | P | N; `12:419`; `R:252–258` | **M0 queue-only** |
| 12.30 | Model crash resource release in arbitrary order | P | D; `24a60268`, `52a3a84b`, `12:1231–1259` | **M0 queue-only**, supports 26.46 |
| 14.10 design half | Specify identity for UUID-less/network backing | P | D; log:3624–3637 | M4’s listed 14.10b |
| 14.11 | Explore deterministic FUSE generations | P | N; `14:474`; log:4830–4833 | Backlog after M3 |
| 17.2b | Fix passthrough/non-owner setgid cases | P | D; `1ed1280`, `17:80` | M1 privilege correctness |
| 17.2c | Investigate passthrough write round-trip cost | P | D; `4fb95db`, `17:112–123` | Led to M1’s 17.2e |
| 17.2d | Investigate overridden callers’ supplementary groups | P | F, unresolved lead; `17:125–136` | M1 correctness / M3 NFS |
| 17.6 | Pin O_DIRECT and inotify behaviour | P | D; `db922fd8`, `17:386–423` | M1 contract proof / M2 tests |
| 17.6b | Pin fanotify/dnotify behaviour | P | N; `17:425–448` | M1 contract proof; no explicit placement |
| 22.6 | Rename cancellation checkpoints to interruption points | P | D; `b838960`, `22:332` | M1 clarity |
| 23.12 | Native-oracle inventory/tests for open flags | P | N; `23:711–735` | M1; overlaps 23.15/12.16 |
| 23.15 | Audit/fix declined-path per-open flags | P | N; `23:1126` | M1 contract correctness |
| 23.16 | Require passthrough at mount | P | **Cancelled**, branch retained unmerged; `23:1166` | None; do not schedule |
| 23.17 | Delete declined write path after kernel support ships | P | N, deferred; `23:1182` | Future kernel dependency, no current milestone |
| 23.18 | Remove comments naming cancelled 23.16 | P/docs | D; `23:1196`; log:4402 | Cleanup only |
| 24.1 | Fedora-policy SELinux testing | P | N; `24:68–87` | Explicitly outside milestones, low-priority backlog |
| 25.9b | Finish crash/status/error-handling rework | P | D; log:3569–3579 | M1 correctness support |
| 25.29 | Pin Google guides for offline review | A | D; log:3547–3557 | M0 review support |
| 25.30 | Require reasons on suppressions | P/checks | D; `de8bd57`, `25:1406` | M0 quality gates |
| 25.31 | Include all header-only libraries in tidy | P/checks | D; `25:1431–1439` | M0 quality gates |
| 25.32 | Pin/index Abseil Tips of the Week | A | D; `8158196`, `25:1543` | M0 review support |
| 25.32b | Fix the guide/index implementation’s review findings | A | D; `212786d`, `25:1443` | M0 review support |
| 25.33 | Preserve Status in messages | P | D; `486772f`, log:4083 | Product diagnostics; M1 support |
| 25.34 | C++ guest helpers, no-new-shell rule and initial port | P | D foundation; `25:1619,2582` | M2’s shell-port programme |
| 25.43 | Log SQLite rollback only on genuine failure | P | N; `25:2176` | M1 diagnostics; no explicit placement |
| 25.45 items 2–3 | Mechanize line widths, spans and commit hygiene | P/checks + S | D; `b1349d6e`, `e716d5dc`, `acff136c` | M0; only other items explicitly listed |
| 25.66 | Disable C++ exceptions and remove aborting APIs | P | N; `25:3290–3318` | **M0 queue-only** |
| 25.75 | Pin kernel bounds used by dcfs branches | P | F, survey found; `notes/25.75-survey-2026-10-24.md` | **M0 queue-only** |
| 25.76 | Manifest every fake and supported injected result | P | N; `25:3548–3564` | **M0 queue-only** |
| 25.82 | Check untracked files before commit | P/checks | D; `2669c40f`, HG:18 | **M0 queue-only** |
| 26.17c | Temporary disk-count budget headroom | P/tests | D; `210e3997/16be46de/ac3374df`, log:4237 | M2 bridge; 26.41 removes it |
| 26.30 | Repair xfstests raw-device support | P | D; log:3603–3611 | M4 xfstests / M2 testing |
| 26.31 | Fix Argon sweep findings | P | D; `20aae36`, log:3462 | Product quality; no explicit placement |
| 26.32 | Fix verified Gemini doc/comment findings | P/docs | D; log:3490 | Product documentation |
| 26.33 | Fix names_random and add shell syntax checks | P/tests | D; `33e90ba`, `26:917` | M2 CI |
| 26.34 | Triage load-sensitive tests | P/tests | D; `6aa8df5`, `26:937` | M2 CI |
| 26.35 | Fix CI failures/mutation base selection | P/tests | D; `8b46484`, `26:963` | M0/M2 gates |
| 26.36 | Investigate PMU/budgets and load sensitivity | P/tests | D initial step; `816f150`, `26:1000` | M2; remainder moved to 26.43 |
| 26.37 | Fix ASan guest/shard failures | P/tests | D; `233baa3`, `26:1175` | M2 CI |
| 26.37b | Review fixes for 26.37 | P/tests | D; `d0c51c8`, `26:1240` | M2 CI |
| 26.44 | Add an actual TCG boot test | P/tests | D; `26:1483` | M2 CI |
| 26.45 | Remove/use misleading requires-kvm tag | P/tests | D; `26:1500` | M2 CI |
| 26.46 | Fix crashed-daemon lock-release/remount race | P | F; fix/reviews recorded, **no conclusive merge record found**; `26:1513–1594` | **Explicit M0 queue-only** |
| 26.47 | Replace other mount-test load-dependent waits | P/tests | N; `26:1596–1613` | **Explicit M0 queue-only** |

### Newly exposed minimum-kernel/product work

| Step | One-line purpose | Class | State / evidence | Milestone served |
|---|---|---|---|---|
| 24.4 | Prevent shutdown/restart serving data absent from ext4 | P | D; `4db2d76c`, H1:310; phase entry stale | **Direct M0 blocker fix for 24.2**, also M1 durability |
| 24.5 | Handle SQLITE_CORRUPT/cache failure correctly on 6.12 | P | F; fix complete and replay/checks underway; H1:358–366 | **Direct M0 blocker fix for 24.2** |
| 24.6 | Use a fusectl signal that actually works on 6.12 | P | D; `07120ea0`, H1:312–314 | **Direct M0 blocker fix for 24.2** |
| 24.7 | Fix/investigate btrfs lookup-read-error test on 6.12 | P | N, approved/queued; H1:272–273,373 | M0/24.2 |
| 24.8 | Prove/model idle-ext4 journal-abort sync behaviour | P | F, brief prepared; H1:285–289,328–331,357 | M0/24.2 and **M1 25.28f** |
| 24.9 | Restrict extra root fsync to kernels needing it | P | F, running; H1:324–327,367–368 | M0/24.2; avoid unnecessary backing I/O |
| 24.10 | Audit formal probes for success/absence/error outcomes | P | F, brief prepared; H1:369–373 | M1 model correctness |
| 24.11 | Find/model/remove three bounded retry races | P | F, running; F81; H1:369–378 | M1’s 25.10a/streaming work; overlap needs reconciliation |

### Agent programme and newer quality work

| Step | One-line purpose | Class | State / evidence | Milestone served |
|---|---|---|---|---|
| **25.69** | Scheduled housekeeping sweeps | A | D; F59 | **Already explicitly M0**, not an off-table step |
| 25.83 | Let test_first judge Starlark/buildozer history | A | F parent; S1/S3 explicitly D (`04da34e0`, `205e1581`); S2 completion not independently established | M0’s 12.25 prerequisite |
| 25.84 | Rewrite dead libpfm download mirror | P/build | D; `4d42770d`, `25:3880` | M0 build unblocker |
| 25.85 | Configurable model chains per role | A | D; `49b3b039`, `25:3898` | General agent operation; indirect M0 |
| 25.86 | Enforce no unapproved binary blobs | P/checks | D; `33cf9212`, `25:3907` | General repository gate |
| 25.87 | Foreman Claude CLI backend | A | D; `7858437e`, `25:3929` | General agent operation |
| 25.88 | Move lanes inside checkout | A | D; `52df5841`, `25:3939` | General agent operation |
| 25.89 | Fix test_first’s known crediting limits | A | D; `b6f0f3e9`, log:5075–5076 | M0 history gate |
| 25.90 | Read provider reset time from errors | A | N; `25:3969–3978` | General agent operation |
| 25.91 | Reduce agents’ fixed instruction load | A | D draft; `fe02a9af`, `dcd65828`, pending note:140 | Agent context/cost |
| 25.92 | Make instruction files harness-independent | A | D; `02035898`, pending note:140 | Agent portability |
| 25.93 | Foreman session continuation, reviews and compaction | A | F/partial as-built; `25:4001–4024` | Agent operation; remainder split into later work |
| 25.94a/b | Replacement Ops/Product dashboard | A | D; B `9db3c9da`, log:5075 | Visibility, not a dcfs acceptance criterion |
| 25.95 | Have foreman validate commit/test-first history | A | Built; explicit final merge hash not established here; `25:4053–4073` | M0 merge process |
| 25.96 | Fix Haiku-requested reviews answering as Sonnet | A | F, parked/restart owed; branch `8d5bfdc6`, F45 | Agent cost/model correctness |
| 25.97 | One-site small-model editing driver | A | D initial tool; F7, `25:4075` | Supports M0 25.72 |
| 25.97b | Strong model decides, small model applies | A | D then superseded; `3c6b80c8`, F17/F19 | Supports M0 25.72 |
| 25.97c | Deciding model edits whole files; retain site listing | A + P burn-down | F; removal `64dee561`; measurement and per-file burn-down underway, `25:4555–4563` | M0 25.72 |
| 25.98 | Read authoritative quota/server meters | A | F; stream meter D, server endpoint work N; `25:4178–4195` | Agent visibility/cost |
| 25.99 / 25.99c | End-of-work checklists and loop check | A + P/checks | D; `b995cabe`, `efb8419d`; loop check intentionally pending activation | M0 process; product loop cleanup still needed |
| 25.100 | Make dashboard tools independent of shell PATH | A | D with review follow-ups; `25:4199–4226` | Agent visibility |
| 25.101 | Dashboard step names and real russ questions | A | D; F4 | Agent/product visibility |
| 25.102 | Keep foreman workers waiting for long commands | A | Built; final merge hash not established; `25:4258–4281` | Agent reliability |
| 25.103 | Enforce no char pointers outside true libc boundaries | P/checks/types | F; matcher `6a06fd74`, sweep held for 25.147; F2 | M0 gates/M2 type migration |
| 25.104 | Test credential-restore failure and poisoned shutdown | P | D; `6905708e`, F13 | M1 correctness |
| 25.105 | Enforce coverage of every existing branch | P/tests | F, first slice started; H2:37; `25:4283–4317` | M0 gates/M4 coverage; major scope addition |
| **25.106** | Model-assisted citation support screening | A | D; `a0c8654e..4f512661`, F31 | Supports M0 citation quality; not the deterministic checker |
| 25.107 | Answer changed-code mutation survivors before merge | P/tests + S | N; F32; `25:4591–4605` | M0; overlaps 25.39b |
| 25.108 | Compact long single-mode foreman sessions | A | F, started; H2:37 | Agent cost |
| 25.109 | Automatically fire follow-up triggers | A | D; `da aed295..eeba5e30` recorded in H2:38¹ | Agent/process reliability; F33 stale |
| **25.110** | Read OpenCode Go usage windows | A | D; `2a463269`, F34 | Agent quota management |
| **25.111** | Quota-percent cost per merged step | A | D; `20c9a64c`, H1:258–259 | **M0 queue-only**, not milestone-row member |
| **25.112** | Mechanically split overlong worker sessions | A | N; `25:4694–4717` | **M0 queue-only** |
| **25.113** | Standard-library hardening in tests | P/tests | N; `25:4719–4729` | **M0 queue-only** |
| **25.114** | Lifetime annotations and dangling checks | P/types/tests | N; `25:4731–4742` | **M0 queue-only** |
| **25.115** | Generate/search helper catalogue and brief skeletons | A | N; `25:4744–4778` | **M0 queue-only**, after clone AST |
| **25.116** | Parse raw inputs into validated boundary types | P | N; `25:4780–4799` | **M0 queue-only**; also M2 type programme |
| **25.117** | Route models by expected cost to outcome | A | D slices a/b `fc20e2ca`, d `454a2d56`, e `10344616`, c `29fc5d12`; H1:332,351 | **M0 queue-only**; live tier configuration still owed |
| **25.118** | Foreman OpenCode backend | A | D; `4eac4e30..504d7f01`, F49 | Agent operation |
| **25.119 / b** | Fix dashboard lane-ahead counts and shadow findings | A | D; `93f3f993`, `19f50e0d`, F53/F64 | Agent visibility |
| **25.120** | Cheaper review prompts, verifier cascade, stable prefixes | A | F, paused by Go exhaustion; F56/F73 | **M0 queue-only** |
| **25.121** | Host-wide Bazel slots/shared toolchain | A/build throughput | N; `25:4896–4920` | **M0 queue-only**, also helps M2 reliability |
| **25.122** | Restrict test_first’s first-commit run to changed tests | A | N; `25:4922–4942` | **M0 queue-only** |
| **25.123** | Route wakes through one orchestrator switch file | A | D; `4250b8f8..72344c92`, F60 | Agent coordination |
| **25.124** | Name Max/agy/OpenCode routes in chains | A | D; `83f4a3cc..9dd24655`, F8 | 25.117 prerequisite |
| **25.125** | Researcher/fact-checker split and citation checks | A | D; `f9ef428d..ae36b2e1`; briefs also recorded in reflog as `b8f542c9` | Agent research quality |
| **25.126** | Classify Go quota refusal and use reset time | A | D; `96e717bd`, F67 | Agent availability |
| **25.127** | Wake orchestrator when foreman exits | A | D; `b6107241..dc0c6836`, F44 | Agent coordination |
| **25.128** | Perishable-pool reserve gate/dashboard model | A | D; `86c4f794..b1291acb`, F74 | Agent spending |
| **25.129** | OpenRouter spending/price and OAuth guards | A | F, running; F75/F76 | Agent spending |
| **25.130** | Handle unreadable proc entries and squash-merged lanes | A | D; `5664dccb`, F58 | Agent lane operation |
| 25.131 | Stop VLOG macro locals triggering const-local rule | P/checks | F, started; H2:39; `25:5078` | M0 quality gate |
| 25.132 | Native-differential test unsupported xattr names | P | F, started; H2:39; `25:5096` | M1 backing equivalence |

¹ The hash is `daaed295`; spacing above is typographic only.

### Latest additions

| Step | One-line purpose | Class | State / evidence | Milestone served |
|---|---|---|---|---|
| **25.140** | Install/enforce commit-msg hook in main and lanes | A/S | D; `a5bfdfc5`, F78 | M0 commit/process gates |
| **25.141** | Flat namespaces and constexpr-value rules/fixes | P/checks/types | N, held for rewrite tool; F79 | M0 gates/M2 type cleanup |
| **25.142** | Read ChatGPT Plus usage | A | D standalone reader; reflog shows rewritten landing `e1de39c6`; F76 still owes wiring | Agent quota management |
| **25.143** | A failed existence/probe check must not mean absence | P/checks | F, brief prepared; F80 says waiting, F85 calls it in flight | M1 correctness; dispatch state inconsistent |
| **25.144** | Apply every applicable check to all binaries; remove escaped polling/libc calls | P/checks/tests | N, inventory/conversions queued; F82 | M0 gates/M2 test trust |
| **25.145** | Introduce FileDescriptorView, close raw-fd hole, remove Leak | P/types | N, held for 25.141/147; F83 | M2 types; fixes holes exposed by M0 25.80 |
| **25.146** | Per-test descriptor-leak/inherited-fd census | P/tests | N; F84 | M0/M2 test protection |
| **25.147** | Compiler-based mechanical rewrite tool | P/tooling | F, blocked on C++ library ABI mismatch; F85 | M0/M2; prerequisite for multiple wide refactors |
| **25.148** | Correct dashboard pool labels and small meter decreases | A | D; `5be6e0bd`, F77 | Agent visibility |
| **25.160** | Survey source-built LLVM tooling and duplicate-library/version checks | P/build/tooling | F, running read-only survey; F100 | Unblocks 25.147 and clone/plugin work; **new substantial M0 dependency** |
| **25.161** | Repair stale/incomplete dashboard panels and Plus wiring | A | N, queued after 25.129; F103 | Agent visibility/spending |
| **25.162** | Diagnose Haiku reviews actually running/recording as Sonnet | A | F, prepared lane/brief; `/home/russ/.cache/dcfs/foreman-prompts/25.162.md:1–7`; F102 lacks step number | Agent cost/model correctness |
| 25.27 embedding survey/experiment/landing | Compare embeddings with deterministic clone/rule baselines | A/tooling research | D evidence: `1acd181f`, `4189831f`; F40/F65; further round shelved F41 | Supports M0 clone/review tooling; no model earned runtime inclusion |
| Unnumbered model trials/screens | Measure models by role, including local/free providers | A | Ongoing; log:4879–4889,5048–5052; F54 | Agent programme, no product milestone |
| Unnumbered dashboard/hooks/meters/ledger jobs | Initial lane dashboard, quota reads, outcome/spend tracking | A | Multiple landings; log:3433,3972,4003,4076 | Agent programme, not independently enumerated milestone steps |
| Unnumbered io_uring/coroutine overhaul | Concurrency and in-flight backing-I/O cancellation | P | N, future work; `R:450–490` | Later product work; **not a current milestone member** |

## 3. Open follow-ups

This inventory uses **status beginning `open`**, as requested. It does not
silently close stale rows. There are **49 such rows: 17 product, 29 agent
infrastructure, 3 process** under the classification above.

### Product — 17 open rows

| ID | Owner | Open work / dependency | Reconciliation |
|---|---|---|---|
| F2 | foreman-2 | 25.103 char-pointer sweep after rewrite tool | Matcher merged; conversion remains. |
| F7 | orchestrator | Feed 25.72 sites through site_edit | Original Totoro/decide/run instructions superseded by 25.97c. |
| F9 | whoever resumes 24.2 | Reuse earlier Alpine pin patch | Check against already-developed 24.2 branch before reuse. |
| F15 | foreman-2 | Own/execute 25.105 after 25.104 | First slice started, not completed. |
| F16 | foreman | Burn down seeded untaken branches | Future campaign, not the gate implementation alone. |
| F39 | foreman-1 | Fix 6.12 failures before 24.2 | 24.4/24.6 merged; 24.5 and wider queue remain. |
| F70 | foreman-2 | Native differential for unsupported xattrs | Now step 25.132, started. |
| F71 | foreman-2 | Exempt VLOG-generated locals correctly | Now step 25.131, started. |
| F79 | orchestrator | 25.141 namespace/constant rules and conversions | Held behind 25.147. |
| F80 | orchestrator | 25.143 fallible predicates/probes | Brief waiting versus “in flight” discrepancy. |
| F81 | sub-orchestrator-1 | 24.11 deterministic race/model/retry fixes | Running according to H1. |
| F82 | orchestrator | 25.144 widen all applicable checks and remove escaped calls/waits | Wide scope; conversions held for rewrite tool. |
| F83 | orchestrator | 25.145 descriptor views/Leak removal | Depends on 25.141/147. |
| F84 | orchestrator | 25.146 descriptor census and cost measurement | Depends on descriptor view work. |
| F85 | orchestrator | 25.147 rewrite tooling | Blocked; source-build survey is F100. |
| F100 | orchestrator | 25.160 LLVM/source-build and duplicate-library/version survey | Running; implementation not yet a sized agreed plan. |
| F101 | orchestrator | Make Google-guide source-anchor check hermetic in CI | CI-only failure; no fix record found. |

### Agent infrastructure — 29 open rows

| ID | Owner | Open work / trigger | Reconciliation |
|---|---|---|---|
| F6 | feeder | Monthly fixed-answer model canary | Not started in records. |
| F12 | foreman | Dashboard follow-ups by owner; briefs name TSV | Overlaps 25.109 dashboard scope. |
| F24 | orchestrator | Graduate DeepSeek after third strong shadow | Configuration/qualification decision still open. |
| F26 | orchestrator | Clean 15 trial worktrees after checking use | Deferred cleanup. |
| F27 | foreman | Treat agy fatal resource errors as fatal | No completion found. |
| F28 | orchestrator | Repair cron wake delivery; remove fired one-shots | Wake routing changed, but row not closed. |
| F30 | foreman-2 | 25.97c measurement and magic-number burn-down | Measurement done; burn-down remains. |
| F32 | foreman-2 | 25.108 then 25.107 | 25.108 started; no completion found. |
| F33 | foreman-2 | 25.109 automatic follow-up triggers | **Stale open:** H2 records `eeba5e30` merged. |
| F37 | orchestrator | Foreman briefs name exact report destination | Still open. |
| F38 | orchestrator | Retarget wakes when returning to OpenCode | 25.123 reduces this to switch-file/config changes. |
| F42 | orchestrator | Move trial scripts/inputs into repository | Still open. |
| F45 | orchestrator | Resume parked 25.96 model-selection fix | Potential overlap with 25.162. |
| F48 | foreman | Avoid meaningless early-window linear forecasts | Later reserve/dashboard redesign may supersede parts; closure absent. |
| F51 | foreman-1 | Prioritize quota/cost model and visualization | **Stale/mostly satisfied:** 25.111 and all named 25.117 slices now recorded merged; live configuration follow-up remains. |
| F55 | foreman-2 | Fix foreman default run directory | No completion found. |
| F56 | orchestrator | Run 25.120 review-path changes | Started, paused until Go reset. |
| F57 | orchestrator | Repeat embedding comparison against AST and IR engines | Waiting for engines; distinct from shelved F41. |
| F66 | orchestrator | Teach OpenCode workers inline commit messages | Next foreman change after 25.120. |
| F68 | orchestrator | Fix OpenCode backend outside checkout tree | Until fixed, jobs restricted to lanes/lane-N. |
| F73 | orchestrator | Resume/pace Go work at reset | Includes rerunning 25.120 and model screens. |
| F75 | orchestrator | 25.129 OpenRouter price/spend guards | Running. |
| F76 | orchestrator | Plus qualification, OAuth guards, meter/pool/router/dashboard wiring | Meter landed; integration remains. |
| F86 | foreman-2 | Pair Claude replies with their actual prompting message | Extra-turn regression test/fix owed. |
| F87 | orchestrator | Refuse a lane already in use | Real collision recorded; gate not completed. |
| F102 | orchestrator | Diagnose Haiku-to-Sonnet review mismatch | Prepared as 25.162. |
| F103 | orchestrator | 25.161 dashboard repair pass | After 25.129. |
| F104 | orchestrator | Fix intermittent Claude-meter reads without retry loops | Investigate, serialize or use age-checked cached readings. |
| F105 | orchestrator | Wake the dispatcher, not always main orchestrator | Next foreman change. |

### Process — 3 open rows

| ID | Owner | Open work |
|---|---|---|
| F3 | foreman-2 | Dispatch from the whole queue, not only M0. |
| F5 | orchestrator | Attribute later escapes to earlier steps’ reviewers. |
| F23 | orchestrator | Turn embedding recommendations into entries/decisions; revisit after completed survey and shelved second round. |

## 4. Merge counts and limits of the evidence

| Requested count | Result |
|---|---|
| Exact product merges since 2026-10-17 | **Could not determine.** |
| Exact agent-infrastructure merges since 2026-10-17 | **Could not determine.** |
| Exact weekly split | **Could not determine.** |
| Why the reflog is insufficient | `.git/logs/refs/heads/main` is readable, but most integrations say only `merge HASH: Fast-forward`. It also contains amended commits, resets, rebases and replayed commits. Counting its lines would double-count or count discarded history. |
| Why plan merge records are insufficient for an exact total | They mix complete steps, slices, commit ranges, cherry-picks and squash landings, and omit some newer deliveries. They are adequate for the individual evidence above, not an exhaustive commit census. |
| Available safe interpretation | Agent work is plainly substantial, but **a numerical product/infrastructure percentage would be invented** without the requested Git history and commit inspection. |

A useful **lower bound**, not a substitute for the missing merge census:

| Period | Confirmed identifiable product deliveries | Confirmed identifiable agent-infrastructure deliveries | Counting unit |
|---|---:|---:|---|
| 2026-10-24 | **At least 6** | **At least 24** | Named step/slice deliveries, **not Git commit counts or effort** |

| Lower-bound set | Included deliveries |
|---|---|
| Product, 6 | 24.4; 24.6; 25.10b; 25.80b; 25.103 matcher slice; 25.104 |
| Agent infrastructure, 24 | 25.69; 25.70; 25.99c; 25.106; 25.109; 25.110; 25.111; 25.117 a+b, c, d, e; 25.118; 25.119; 25.119b; 25.123; 25.124; 25.125; 25.126; 25.127; 25.128; 25.130; 25.140; 25.142; 25.148 |

## Bottom line

| Planning question | Inventory answer |
|---|---|
| Is every lane doing unrelated work? | **No.** The 6.12 failures directly block M0; retry/probe work serves M1; descriptor work serves M2. |
| Has agent infrastructure displaced the agreed sequence? | **Yes, substantially in scope and dispatch attention.** Routing, backends, meters, dashboards and coordination are now an explicit body of work, mostly without milestone-row membership. The available evidence does not establish its exact share of effort. |
| Is M0 still the original one-week gates milestone? | **No.** Its current row already contains campaigns and research; the queue adds more, and source-built LLVM tooling is now a new dependency. |
| What specifically needs revisiting? | Separate product acceptance from agent-operating improvements; reconcile table versus queue; close stale records; resolve overlapping steps; give the remaining M0 work a bounded acceptance scope rather than continuing to enlarge “Gates.” |
| What remains unknown? | Exact Git-history counts, complete current live-run state, some parent-step merge closures, release coverage/xfstests targets, packaging scope, and reliable calendar estimates. |

