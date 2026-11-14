# F941 deciding FIX round 1 (Hamming 398-403, Main 400 and 404)

One line per finding; status is `todo`, `done <commit or note>` or
`Main` (not Erlang's to decide). Reports are under
`~/.cache/dcfs/foreman-runs/hamming-f941d-*/report.md`.

## Rules (399)

- R1 pacing removal is a rule change: Main: F958 rewrites
  pace-claude-quota and spend-perishable-quota, and lands straight after
  F941 (Hamming 414).
- R2 chain cells: seat in a leaf pool, multi-window seat, live-structure
  inventory in README-admission-quota-reference.md: done 46ace4030.
- R3 README-admission-quota-reference.md:17-19 wording: done 46ace4030.
- R4 split the F941 row into russ's goals and Main's rulings: done.
- R5 admission_chain_reference.tla "russ moves a coordinator's seat": done
  46ace4030.

## Main 400

- M1 Main as the root of every chain, model and production; Main's cost
  per job from its own session transcripts: done 46ace4030 (model) and
  cdbbde77e (production).

## Main 404

- M2 stale pacing comments: BUILD.bazel:1611, foreman.py:1885 and 4905,
  README.md:3368, admission.py:381 and 585, cost_reserve.py:7 and 10,
  config/pools.toml:52 (and its header documents reserve),
  priority_class.py:4: done (priority_class.py:4 was already true here);
  pools.toml documents reserve and period_hours and drops
  hold_over_pace.

## Plumbing (401)

- P1 start_drainer leaks DCFS_JOB, DCFS_TURN_RESERVATION and
  DCFS_TURN_ORIGINS into drained turns (red first): done 1a870b6a3.
- P2 README.md:1387-1388 vs :1421 on measurement reads: done.
- P3 README.md admission synopsis and the chain plumbing description: done
  ("Coordinator chains").
- P4 BUILD.bazel:1611-1613 stale comment, placement: done.
- P5 docstrings: turn_claims, queue: done.
- P6 80 columns: foreman_session.py 418, 1095, 1099, 1367;
  foreman_session_test.py:1336; gate_trace_validate_progress_test.py:31:
  done.
- P7 foreman_session.py:1166 continuation alignment: done.
- P8 foreman_session.py:1056-1057 OSError branch cause: done, removed: the
  queue age is the open message's fstat, so no stat by name can fail.
- P9 commit metadata: c627391a0 subject, body lines over 72 in 7 commits
  (9396fb719, fa288ceac, ...): todo, at the history rewrite.

## Admission (402)

- A1 roster error row without 'chain' crashes funding_unknown (red first):
  done cdbbde77e.
- A2 dead code kept by tests (pace_line, budget_rate, burn_rate,
  cost_estimate, admit_model, COST_WINDOW, read_draws, --cost-rate,
  --runs, --turn help): done, with the tests that only exercised them;
  the multi-pool tests moved to the check command.
- A3 ledger breaches never pruned (red first): done a2d8b2a0b.
- A4 admission_reservations_test.py:638 name says refuses: done (it is
  the control of the next test).
- A5 stale test names and comments after the flips: done.
- A6 chains funded in alphabetical order: done, funded in the deferred
  sweep's order (captures/chain-order-red.log).
- A7 check_identity refuses a retry when the measured maximum changed:
  done f987dd921.

## Formal (403)

- F1 PriorityInherited cannot fail; known bug with counterexample: done
  (no-inherit).
- F2 meter coverage: Ceiling 4+, launch-after-release witness, TypeOK:
  done.
- F3 meter coverage trust-completion counterexample capture: done.
- F4 README-admission-reservation-ledger.md stale; no README for
  admission_meter_coverage.tla: done (and the retention sentence).
- F5 formal/README.md contents: done.
- F6 chain model funds one chain: model several or state and row: stated,
  row F959.
- F7 ClosedFormSupply checked only at time 0: narrowed, row F960.
- F8 online witness rule has no model: model or row: row F961.
- F9 "multi-slot" in README-admission-service.md and notes: done.
- F10 BoundedWait vacuous in MC_admission_service_shared.cfg: dropped,
  with a comment.
- F11 admission_service known-bug counterexamples not captured: done.
- F12 notes state counts without capture: done (chain-cells-green.log).
- F13 F949 row stale: done.
- F14 notes: funding-unknown red's expectation edited, say so: done in
  the "Leaf supply" section (its last paragraph).

## Style (405)

- S1 commit bodies over 72 columns (7598f7f6d, e64ef620e, 28c20917d,
  fa288ceac, 9396fb719, c627391a0, fa3f47811, ec6feeff4): at the history
  rewrite, with P9.
- S2 7598f7f6d needs a "Failing first" heading quoting
  dependency-single-slot-counterexample.log: at the history rewrite.
- S3 the notes' state counts: F12.

## Found while fixing

- formal/README-admission.md mapped `over` and `Deciding` to the deleted
  burn budget: marked as no longer in production. Row F858 (cost_estimate)
  closed as done.

