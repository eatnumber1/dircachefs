<!-- SPDX-License-Identifier: MIT -->
# gate_order: who the Bazel gate admits next

`gate_order.tla` models the order in which `tools/agents/bazel_gate.py`
admits claims through `tools/agents/gate_queue.py`: a starvation-free gate
with land priority (Main, 2026-11-06, F632). It does not model the
flocks: `gate.tla` does. The problem, the design and its mapping to the code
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
| `unordered` | any waiter (today's race) | `LandRuns` |
| `fifoOnly` | the head of `nlq`, whether or not the land waits | `LandAhead` |

`LandAhead`: no non-land passes while the land waits. `OneAhead`: at most one
non-land has passed and not been admitted, the claim the land may have to wait
for. `LandRuns` is a liveness property under weak fairness of every step;
`OtherRuns` holds because the land arrives once: lands ahead of everything is a
priority, so a stream of lands would starve the other claims, and the design
accepts that. The control cfg checks all four; each known bug fails the one
property above.

## Scope

Two units, a land that needs both and two small claims, the shape of the
starvation. The code's refinement of the model is checked by `gate_queue_test`
and `bazel_gate_test`, not by TLC (the row `gate_queue` in
`tools/repo_shape_models.txt` says why there is no trace).
