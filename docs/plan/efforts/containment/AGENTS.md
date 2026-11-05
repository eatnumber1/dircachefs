# Effort: containment (lane containment, P2, and guard parity)

Index of links, not copies. Foreman: Dijkstra (was foreman-9).

## Slices

The ids are those of the deploy design's section 8 (`S3c` is its 3c).

| Slice | What it does | State | Row |
|---|---|---|---|
| S1-S2a | The formal model, the launcher's read-only mounts (`--ro_dirs`, `--rw_dirs`), `dashboard.py` no longer fetching into main | merged | F347 |
| S3a | The atomic-write library (`atomic_file`) | merged | F347 |
| S3b | The spool request and answer format (`spool_protocol`) | merged | F347 |
| S3d | The runner's state machine over a fake git (`spool_runner`) | merged (9adc749a) | F347 |
| S3c | The client: submit a request, wait for the answer, `spool_request` | merged (2026-11-03) | F347 |
| S3e | The real git and bazel operations, the runner's main and service unit, trace events, acceptance | part 1 merged (e248fab9: real Operations, runner main and service unit); part 2 left: trace events with a replay test, real `merge_lane --check` acceptance; typed refusal booked as F491 | F347 |
| S4 | Every dispatched worker and review runs inside the sandbox; then flip the default and lift the lane cap | landed 2026-11-03 (3afe2247b); default flipped, cap lifted; `/dev/kvm` fix on `p2-kvm` (acceptance: `lane_sandbox_guest_test` lists and opens a `/dev/kvm` node under foreman's flags; host: the `kvm` check of `lane_acceptance`) | F348 |
| S5 | `merge_lane` and keep-ref go through `spool_request`; rule text | unblocked (S3c, S3e part 1 merged); queued, not an exit blocker | F347 |
| S6 | Real traces from the runner; the registry row | queued, last | F347 |
| S7 | Foreman turns run in the sandbox too, through host-side dispatch; exactly one route to Main per foreman (Main's socket alone or a host-side relay), never the `cc-socks` directory (deploy note 8b) | queued, not an exit blocker (russ, 2026-11-05, relayed by Main and Lamport: "OK, S7 doesn't need to block.") | F441 |
| S8 | Hide `/run/user/UID` from every sandboxed process (user systemd and D-Bus are an escape; model property and a red test first); workers and reviews get no session sockets (deploy note 8b) | queued, not an exit blocker | F442 |
| Callers | The model's callers (sweep, cron, wake, foreman_session, collector) with the lane each passes; liveness that every dispatched job runs; the sweep known bug (lane is main) fails it (russ, 2026-11-04) | authored (branch `p2-model-callers`), in review; normal priority | F529 |
| G | Guard parity across claude, opencode and agy | queued behind S4 | F350 |

Order (Main, 2026-11-02): S4, flip the default, lift the cap, with S3c, S3e
and S5 beside it. The cap covers dispatched workers and reviews (Main,
2026-11-03); S7 and S8 follow the flip and do not block it. Landing and
merging stay on the host.

## Scope

- russ, 2026-10-31: "Go ahead with (a). I'd prefer mechanization in this part
  to keep main clean and healthy." Deploy lane containment: every dispatched
  worker and review runs in `lane_sandbox`; foreman_session turns run with
  main and its `.git` read-only; the only writes to main go through one
  host-side runner fed by a spool directory.
- russ, 2026-11-01: "We need feature parity across model providers. So if we
  have guards and gates, they need to work across everything. (opencode,
  claude code, agy)"

## Design and model

- [Deploy design](/docs/plan/notes/lane-containment-deploy-2026-10-31.md)
  (sections 5 the runner, 6 model, 8a slice-3 decisions)
- [Model](/formal/lane_containment.tla),
  [README](/formal/README-lane-containment.md)
- [Guard parity research](/docs/plan/notes/guard-parity-research-2026-11-01.md),
  [design](/docs/plan/notes/guard-parity-design-2026-11-01.md),
  [rule](/docs/rules/process/guards-for-every-cli.md)

## Rules that bear on it

[process index](/docs/rules/index-process.md),
[orchestrator checklist](/docs/rules/checklist-orchestrator.md), the
[orchestrator rules](/docs/rules/orchestrator/chain-free-local-fit.md).

## Branches

- `p2-s3e-part2` (lane 10): S3e part 2a, the runner's trace and its replay on
  the model; authored, waits for a deciding review.
- `p2-model-callers` (lane 7): the model's callers (F529); authored, waits for
  a deciding review.
- `p2-index-s3-landed` (lane 4): this index and the landing lessons (F492).

## Open rows and queue

F347 (S3e part 2b: the real `merge_lane --check` acceptance; S5), F441 (S7),
F442 (S8), F350 (guard parity code), F491 (typed refusal), F492 (landing
lessons), F529 (callers), the `/dev/kvm` regression (no row yet), F165, F142,
F206, F328.

## Waiting on

The deciding reviews of S3e part 2a and of the callers slice (containment and
model work go to Opus once Max opens, 2026-11-06 08:00Z), and a lane for the
`/dev/kvm` fix.

Never end a turn idle with work queued (Main, 2026-11-01): one of (a) a run
in flight whose completion wakes you, (b) one line saying what blocks you,
(c) an empty queue.
