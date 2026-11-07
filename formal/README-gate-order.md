<!-- SPDX-License-Identifier: MIT -->
# gate_order: who the Bazel gate admits next

`gate_order.tla` models the order in which `tools/agents/bazel_gate.py`
admits claims, for the starvation-free gate with land priority (Main,
2026-11-06). It does not model the flocks: `gate.tla` does.

## The problem

`reserve` (`tools/agents/bazel_gate.py`) serves the claims in the order of
admission, but admission is an flock, and flock(2) does not order the callers
that wait for it. A land's presubmit is a full claim (four units of four):
it holds admission while it takes units as they are released, so all the other
claims queue behind it, and the next to hold admission is whichever waiter
wins the wake-up. On 2026-11-06 a presubmit waited two hours with 19 gate
processes competing and load 38, and nothing landed for three. `/proc/locks`
at 20:25 PST showed the head, a full `bazel test //tools/...`, waiting on all
four units that three other claims held, and five more claims queued.

## The model

Claims arrive (the small ones again and again, the land once), join a queue,
and one at a time hold admission: it takes units as they are released and
runs when it has its weight, then admission passes. The choice of the next
holder is the thing under test:

| Bug | The next holder | Fails |
|---|---|---|
| none | the first land in the queue, else the first claim | nothing |
| `unordered` | any waiter (today's flock race) | `LandRuns` |
| `fifoOnly` | the first claim (no land priority) | `LandAhead` |

`LandRuns` is a liveness property under weak fairness of every step but the
choice, which is the race itself (a choice enabled only while admission is
free is not continuously enabled, so weak fairness does not rescue a
claim the race never picks). `OtherRuns` holds because the land arrives once:
lands ahead of everything is a priority, so a stream of lands would starve the
other claims, and the design accepts that.

## Scope

Two units, a land that needs both and two small claims, the shape of the
starvation. The implementation (a ticket per claim, a wait on the next live
ticket as in `land_lock.tla`, and a file that a land holds shared while it
waits and that the others take exclusively before they queue) is the next
step; its refinement of this model is checked by `gate_queue_test` and
`bazel_gate_test` (`tools/agents/README.md`, "The queue in front of
admission"), not by TLC.

## Also in the land-throughput design: cheap checks before the slot

S2 (dc3b2db1, 2026-11-07) waited over an hour in the gate, ran the full
presubmit (1,168 tests green), and then failed `diff_coverage` on four
uncovered branches, so it needs another full presubmit (Main). A check that is
cheap and certain to fail must not cost a full claim. The land design runs the
checks that need no full presubmit before the land takes its full claim: the
diff-coverage of the branch's own tests (`diff_coverage` on the affected
tests alone, a small claim), then `repo_shape` and the style checks. Only a
branch that passes them queues for the full claim, and a failure there costs
one small claim. Whether coverage over the affected tests equals coverage over
the full run is the open question; a gap makes the early check advisory
(`land.py` still runs the full one at step 4).
