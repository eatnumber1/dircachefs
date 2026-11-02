# Effort: containment (lane containment, P2, and guard parity)

Index of links, not copies. Foreman: Dijkstra (was foreman-9).

## Slices

The ids are those of the deploy design's section 8 (`S3c` is its 3c).
"Done" means merged to main.

| Id | What it does, in plain words | State | Row |
|---|---|---|---|
| S1 | The formal model and trace spec of the containment design | done | |
| S2 | The launcher can mount main read-only (`--ro_dirs`, `--rw_dirs`) | done | |
| S2a | `dashboard.py` stops fetching into main | done | |
| S3a | The atomic-write library (`atomic_file`) | done | |
| S3b | The spool request and answer format (`spool_protocol`) | done | |
| S3d | The runner's state machine over a fake git (`spool_runner`) | done | |
| S3c | The client: submit a request, wait for the answer, `spool_request` | in flight (lane 4) | F347 |
| S3e | The real git and bazel operations, the runner's main and service unit, trace events, acceptance | in flight (lane 10) | F347 |
| S4 | Every dispatched worker and foreman turn runs inside the sandbox; then flip the default and lift the lane cap | in flight (lane 7) | F348 |
| S5 | `merge_lane` and keep-ref go through `spool_request`; rule text | after S3c | F347 |
| S6 | Real traces from the runner; the registry row | last | F347 |
| G | Guard parity across claude, opencode and agy | paused behind S4 | F350 |

Order (Main, 2026-11-02): S4, flip the default, lift the cap, with S3c, S3e
and S5 beside it. Landing and merging stay on the host.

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

- `p2-spool-client` (lane 4), `p2-sandbox-wrap` (lane 7),
  `p2-runner-ops` (lane 10).

## Open rows and queue

F347 (slice 3: real Operations, inotify loop, runner main, trace events,
acceptance), F348 (slice 4: sandbox wrap of foreman.py and foreman_session.py),
F350 (guard parity code), F165, F142, F206, F328.

## Waiting on

The three in-flight runs (S3c, S3e, S4).

Never end a turn idle with work queued (Main, 2026-11-01): one of (a) a run
in flight whose completion wakes you, (b) one line saying what blocks you,
(c) an empty queue.
