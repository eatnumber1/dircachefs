<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# gate_order: who the Bazel gate admits next

`gate_order.tla` models the order in which `tools/agents/bazel_gate.py`
admits claims through `tools/agents/gate_queue.py`: a gate in which a land
goes ahead of the other claims and no claim is let in by the wake-up order of
a flock (Main, 2026-11-06, F632). It does not model the flocks: `gate.tla`
does. The problem, the design and its mapping to the code
are in `tools/agents/README.md`, "The queue in front of admission".

## The model

A non-land claim takes a ticket (`nlq`, in arrival order) and passes the
`lands-waiting` file only as the head of `nlq` and while the land does not
wait; the land passes at once. The claims that passed race for admission
(`Acquire`: any of them, because flock orders no waiters). The holder takes
units as they are released and runs when it has its weight (`Admit`), which
ends its ticket. The choice under test is who may `Pass`:

| Bug | Who passes | Fails |
|---|---|---|
| none | the head of `nlq`, while the land does not wait; the land at once | nothing |
| `unordered` | any waiter | `LandRuns` |
| `fifoOnly` | the head of `nlq`, whether or not the land waits | `LandAhead` |

`LandAhead`: no non-land passes while the land waits. `OneAhead`: at most one
non-land has passed and not been admitted, the claim the land may have to wait
for. `LandRuns` is a liveness property under weak fairness of every step.
`OtherRuns` holds because the land arrives once. Lands ahead of every other
claim is Main's order (land throughput first, 2026-11-06), so the other claims
are not starvation-free: while a land waits, the head of the others waits, and
a land that comes back each time keeps it waiting. That is the known
limitation: `Returning` lets the land come back, and
`known_bugs/gate_order_returning_land.cfg` fails `OtherRuns` for it (alone, so
the failure is its), while `MC_gate_order_returning.cfg` checks that the
invariants and `LandRuns` still hold. The witness is one land that returns; in
practice the cost is overlapping lands of several lanes (the next land holds
`lands-waiting` while the last one waits or runs), which one `Land` cannot
express. The control cfg checks all four properties with one land.
`unordered` fails `LandRuns` (its only temporal property); `fifoOnly` fails
`LandAhead` and, in `known_bugs/gate_order_fifo_only_lands.cfg` (the property
alone), `LandRuns`.

## Scope

Two units, a land that needs both and two small claims, the shape of the
starvation. The code's refinement of the model is checked by `gate_queue_test`
and `bazel_gate_test`, not by TLC (the row `gate_queue` in
`tools/repo_shape_models.txt` says why there is no trace).
