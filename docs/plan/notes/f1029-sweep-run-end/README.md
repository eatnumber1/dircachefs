# Run-end sweep review repairs

The fixes append to `467c09c50`; the reviewed history is unchanged.

## Findings

1. `deferred_launch_test.py:DeferredLaunchTest` now probes a separate
   descriptor with `LOCK_EX | LOCK_NB` inside `_update_reason` and
   `_remove`. Both real inner operations still run and their resulting
   state is checked. Lock ownership, not a timed wait, decides the result.
2. `deferred_launch.py` documents the actual order in `main`: run
   `admit_waiting`/`start_admitted`, read the resulting ledger, then enter
   `sweep`'s folder lock over idle notification and the record walk.
   Waiting for an admitted foreman while holding that lock would deadlock
   with its `remove`/`update_reason`. The lock also serializes cancel and
   record writers; locked paths use the inner writers without reacquiring.
3. The subject of `519a497bd` has the wrong prefix. It stands: rewriting
   reviewed history is forbidden. New subjects use the required prefix.
4. `519a497bd` and `467c09c50` combined code and tests. This cannot be
   repaired by splitting history now; committed failure evidence supplies
   the missing accessible record, not a claim of tests-only history.
5. [writer-lock-red.log](captures/writer-lock-red.log) preserves the
   original `.review/F1029-fold8-red.log` byte for byte, including its
   command, cwd, exit, date and source-commit header. It records both old
   writer tests failing on `519a497bd` plus the then-uncommitted tests.
6. Direct `mock.patch.object(foreman, "start_sweep")` is the one stub
   mechanism in both test modules. The helper, source-regex meta-test and
   hard-coded class list are removed. This replaces indirect patch setup
   with the existing standard mechanism rather than adding a registry.
7. `foreman.py:sweep_at_run_end` names `main` as caller, including its
   refusal helper, and says the returned raw fd must neither be closed nor
   kept: process exit, not Python object lifetime, releases the sweep.

The requested Hamming digest and both review run folders were absent in
the worker's visible filesystem. The numbered brief supplied these
findings. No Carbon correctness list was received during this repair.

Delegated: none; the brief authorizes no delegation lane.
