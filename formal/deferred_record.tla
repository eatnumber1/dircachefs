\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE deferred_record -------------------------
(* F1305: one deferred launch's record                                   *)
(* (tools/agents/deferred_launch.py), the sweeps that start runs of it   *)
(* and the runs themselves (foreman.py --deferred-id). The job the       *)
(* record stands for starts at most once, however many runs a sweep      *)
(* starts: a run's wait for admission has no bound, so the claim a       *)
(* sweep writes (CLAIM_SECONDS) keeps no later sweep off. Variant        *)
(* "recheck" is the design: a write of the record happens only while     *)
(* the record is still there, in one step with that check. The other     *)
(* variants are known bugs. The argument: README-deferred-record.md.     *)
EXTENDS Naturals, FiniteSets
CONSTANTS Runs, Variant
VARIABLES file, sweep, pc, starts
vars == <<file, sweep, pc, starts>>
ASSUME Variant \in {"recheck", "sweepWriteBack", "refusalWriteBack"}

(* file: the record exists. sweep: a sweep holds a copy of the record    *)
(* it loaded. pc: each run's step. starts: how often the job started.    *)
TypeOK == /\ file \in BOOLEAN
          /\ sweep \in {"idle", "loaded"}
          /\ pc \in [Runs -> {"unstarted", "checking", "passed",
                              "refusing", "started", "refused"}]
          /\ starts \in 0..Cardinality(Runs)

Init == /\ file = TRUE
        /\ sweep = "idle"
        /\ pc = [r \in Runs |-> "unstarted"]
        /\ starts = 0

(* A sweep reads the records (sweep's load).                             *)
SweepLoad == /\ sweep = "idle"
             /\ file
             /\ sweep' = "loaded"
             /\ UNCHANGED <<file, pc, starts>>

(* The sweep claims the record it loaded and starts a run of it (_try).  *)
(* In "sweepWriteBack" the claim writes the copy whatever became of the  *)
(* record; otherwise it writes, and starts the run, only while the       *)
(* record is there.                                                      *)
SweepClaim(r) ==
    /\ sweep = "loaded"
    /\ pc[r] = "unstarted"
    /\ IF Variant = "sweepWriteBack" \/ file
          THEN /\ file' = TRUE
               /\ pc' = [pc EXCEPT ![r] = "checking"]
          ELSE UNCHANGED <<file, pc>>
    /\ sweep' = "idle"
    /\ UNCHANGED starts

(* A run passes every capacity check.                                    *)
Pass(r) == /\ pc[r] = "checking"
           /\ pc' = [pc EXCEPT ![r] = "passed"]
           /\ UNCHANGED <<file, sweep, starts>>

(* A run that passed removes the record and starts the job, or finds    *)
(* the record gone and is refused as cancelled (remove).                 *)
Remove(r) == /\ pc[r] = "passed"
             /\ IF file
                   THEN /\ file' = FALSE
                        /\ starts' = starts + 1
                        /\ pc' = [pc EXCEPT ![r] = "started"]
                   ELSE /\ pc' = [pc EXCEPT ![r] = "refused"]
                        /\ UNCHANGED <<file, starts>>
             /\ UNCHANGED sweep

(* A run refused for capacity reads the record to rewrite its reason    *)
(* (update_reason); a record gone refuses it as cancelled.               *)
RefuseLoad(r) == /\ pc[r] = "checking"
                 /\ pc' = [pc EXCEPT ![r] = IF file THEN "refusing"
                                                    ELSE "refused"]
                 /\ UNCHANGED <<file, sweep, starts>>

(* It writes the record: in "refusalWriteBack" whatever became of it,   *)
(* otherwise only while it is there.                                     *)
RefuseWrite(r) == /\ pc[r] = "refusing"
                  /\ file' = (Variant = "refusalWriteBack" \/ file)
                  /\ pc' = [pc EXCEPT ![r] = "refused"]
                  /\ UNCHANGED <<sweep, starts>>

(* Every removal that starts nothing: `deferred_launch.py cancel`, the   *)
(* sweep's end of a record whose entry is on no chain, _try's when the   *)
(* run cannot be started, and foreman.py's drop_deferred_record on a     *)
(* refusal for good or a crash it catches.                               *)
Cancel == /\ file
          /\ file' = FALSE
          /\ UNCHANGED <<sweep, pc, starts>>

Next == \/ SweepLoad \/ Cancel
        \/ \E r \in Runs : \/ SweepClaim(r) \/ Pass(r) \/ Remove(r)
                           \/ RefuseLoad(r) \/ RefuseWrite(r)

Spec == Init /\ [][Next]_vars

(* The job starts at most once.                                          *)
StartsOnce == starts <= 1

(* A record whose job started does not come back.                        *)
StartedStaysGone == starts > 0 => ~file
=============================================================================
