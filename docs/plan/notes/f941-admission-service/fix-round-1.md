# F941 deciding FIX round 1 (Hamming 398-403, Main 400)

One line per finding; status is `todo`, `done <commit or note>` or
`Main` (not Erlang's to decide). Reports are under
`~/.cache/dcfs/foreman-runs/hamming-f941d-*/report.md`.

## Rules (399)

- R1 pacing removal is a rule change: Main.
- R2 chain cells: seat in a leaf pool, multi-window seat, live-structure
  inventory in README-admission-quota-reference.md: todo.
- R3 README-admission-quota-reference.md:17-19 wording: todo.
- R4 split the F941 row into russ's goals and Main's rulings: todo.
- R5 admission_chain_reference.tla "russ moves a coordinator's seat": todo.

## Main 400

- M1 Main as the root of every chain, model and production; Main's cost
  per job from its own session transcripts: todo.

## Plumbing (401)

- P1 start_drainer leaks DCFS_JOB, DCFS_TURN_RESERVATION and
  DCFS_TURN_ORIGINS into drained turns (red first): todo.
- P2 README.md:1387-1388 vs :1421 on measurement reads: todo.
- P3 README.md admission synopsis and the chain plumbing description: todo.
- P4 BUILD.bazel:1611-1613 stale comment, placement: todo.
- P5 docstrings: turn_claims, queue: todo.
- P6 80 columns: foreman_session.py 418, 1095, 1099, 1367;
  foreman_session_test.py:1336; gate_trace_validate_progress_test.py:31: todo.
- P7 foreman_session.py:1166 continuation alignment: todo.
- P8 foreman_session.py:1056-1057 OSError branch cause: todo.
- P9 commit metadata: c627391a0 subject, body lines over 72 in 7 commits
  (9396fb719, fa288ceac, ...): todo, at the history rewrite.

## Admission (402)

- A1 roster error row without 'chain' crashes funding_unknown (red first):
  todo.
- A2 dead code kept by tests (pace_line, budget_rate, burn_rate,
  cost_estimate, admit_model, COST_WINDOW, read_draws, --cost-rate,
  --runs, --turn help): todo.
- A3 ledger breaches never pruned (red first): todo.
- A4 admission_reservations_test.py:638 name says refuses: todo.
- A5 stale test names and comments after the flips: todo.
- A6 chains funded in alphabetical order: todo.
- A7 check_identity refuses a retry when the measured maximum changed:
  todo.

## Formal (403)

- F1 PriorityInherited cannot fail; known bug with counterexample: todo.
- F2 meter coverage: Ceiling 4+, launch-after-release witness, TypeOK: todo.
- F3 meter coverage trust-completion counterexample capture: todo.
- F4 README-admission-reservation-ledger.md stale; no README for
  admission_meter_coverage.tla: todo.
- F5 formal/README.md contents: todo.
- F6 chain model funds one chain: model several or state and row: todo.
- F7 ClosedFormSupply checked only at time 0: todo.
- F8 online witness rule has no model: model or row: todo.
- F9 "multi-slot" in README-admission-service.md and notes: todo.
- F10 BoundedWait vacuous in MC_admission_service_shared.cfg: todo.
- F11 admission_service known-bug counterexamples not captured: todo.
- F12 notes state counts without capture: todo.
- F13 F949 row stale: todo.
- F14 notes: funding-unknown red's expectation edited, say so: done in
  the "Leaf supply" section (its last paragraph).
