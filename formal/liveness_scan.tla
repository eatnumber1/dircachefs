\* SPDX-License-Identifier: MIT
-------------------------- MODULE liveness_scan --------------------------
(***************************************************************************)
(* The edge-triggered report of the liveness scan                          *)
(* (tools/agents/liveness_scan.py, docs/plan/notes/liveness-scan-         *)
(* 2026-11-07.md) for one (foreman, predicate): Scanners run at once, as   *)
(* senders and turn ends do. A scan takes the ledger lock, observes the   *)
(* world (the fingerprint of the finding, or "none"), updates the ledger   *)
(* and reports; it then releases the lock. The world changes at any time.  *)
(*                                                                         *)
(* A state STARTS when a finding is confirmed at its second consecutive    *)
(* sighting of the same fingerprint (count 2): one report, marked in the   *)
(* ledger (reported) only when its send succeeded (SendFails). The state   *)
(* lasts, whatever the fingerprint does, until two consecutive scans see   *)
(* "none" (absent 2): one report that it ENDED. A report is never repeated *)
(* while the state lasts (a flap of one scan does not end it).             *)
(*                                                                         *)
(* Checked: a start never follows a single sighting                        *)
(* (NoReportOnOneSighting); an end never follows a single absence          *)
(* (NoEndOnOneAbsence); starts and ends alternate (OneReportPerState); a   *)
(* failed send ends the scan and the next one retries.                     *)
(* Bug = "observeBeforeLock" reads the world before taking the lock, so    *)
(* a stale observation can confirm after the state cleared; the invariant  *)
(* NoReportOnOneSighting catches it (control). Bug = "endOnOneAbsence"     *)
(* ends the state at one absence; NoEndOnOneAbsence catches it (control).  *)
(* The ghost history records the true world at each scan, so a stale       *)
(* observation shows as a report after one real sighting.                  *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Scanners, Fingerprints, MaxSteps, SendFails, Bug

NoneFp == "none"
Worlds == Fingerprints \cup {NoneFp}

VARIABLES world,        \* the current fingerprint of the finding, or none
          lockHolder,   \* the scanner holding the ledger lock, or "free"
          pc,           \* per scanner: idle, held, observed
          seen,         \* ledger: the fingerprint last seen, or none
          count,        \* ledger: its sightings in a row
          reported,     \* ledger: a start was reported, no end yet
          absent,       \* ledger: consecutive "none" scans (at most 2)
          obs,          \* per scanner: what it observed this scan
          lockWorld,    \* ghost: the world when the scanner took the lock
          obs1, obs2,   \* ghost: the last two true observations
          lastEv,       \* ghost: the last report, none, start or end
          bad,          \* ghost: a violation, with its name
          steps         \* ghost: the world changes so far

vars == <<world, lockHolder, pc, seen, count, reported, absent, obs,
          lockWorld, obs1, obs2, lastEv, bad, steps>>

Init == /\ world = NoneFp
        /\ lockHolder = "free"
        /\ pc = [s \in Scanners |-> "idle"]
        /\ seen = NoneFp
        /\ count = 0
        /\ reported = FALSE
        /\ absent = 0
        /\ obs = [s \in Scanners |-> NoneFp]
        /\ lockWorld = [s \in Scanners |-> NoneFp]
        /\ obs1 = NoneFp
        /\ obs2 = NoneFp
        /\ lastEv = "none"
        /\ bad = "ok"
        /\ steps = 0

Change(w) == /\ steps < MaxSteps
             /\ world' = w
             /\ steps' = steps + 1
             /\ UNCHANGED <<lockHolder, pc, seen, count, reported, absent,
                            obs, lockWorld, obs1, obs2, lastEv, bad>>

\* Take the lock; the correct scan observes while holding it.
Lock(s) == /\ pc[s] = "idle"
           /\ lockHolder = "free"
           /\ lockHolder' = s
           /\ pc' = [pc EXCEPT ![s] = "held"]
           /\ obs' = IF Bug = "observeBeforeLock" THEN obs ELSE
                        [obs EXCEPT ![s] = world]
           /\ lockWorld' = [lockWorld EXCEPT ![s] = world]
           /\ UNCHANGED <<world, seen, count, reported, absent, obs1, obs2,
                          lastEv, bad, steps>>

\* The buggy scan observed before it queued for the lock.
EarlyObserve(s) == /\ Bug = "observeBeforeLock"
                   /\ pc[s] = "idle"
                   /\ obs' = [obs EXCEPT ![s] = world]
                   /\ UNCHANGED <<world, lockHolder, pc, seen, count,
                                  reported, absent, lockWorld, obs1, obs2,
                                  lastEv, bad, steps>>

\* Update the ledger from the observation.
Observe(s) ==
    LET o == obs[s]
        newCount == IF o = NoneFp THEN 0
                    ELSE IF o = seen THEN (IF count >= 2 THEN 2 ELSE count + 1) ELSE 1
    IN /\ pc[s] = "held"
       /\ lockHolder = s
       /\ seen' = o
       /\ count' = newCount
       /\ absent' = IF o = NoneFp THEN (IF absent >= 2 THEN 2 ELSE absent + 1)
                    ELSE 0
       /\ obs1' = lockWorld[s]
       /\ obs2' = obs1
       /\ pc' = [pc EXCEPT ![s] = "observed"]
       /\ UNCHANGED <<world, lockHolder, reported, obs, lockWorld, lastEv, bad,
                      steps>>

\* A start is pending: confirmed and not yet reported.
StartDue == seen # NoneFp /\ count >= 2 /\ ~reported

\* An end is pending: reported, and the state has been absent long enough.
EndDue == reported /\ absent >= (IF Bug = "endOnOneAbsence" THEN 1 ELSE 2)

\* Report the start of a state, or the send fails and the next scan retries.
Report(s) ==
    /\ pc[s] = "observed"
    /\ StartDue
    /\ \/ \* the send succeeded
          /\ reported' = TRUE
          /\ lastEv' = "start"
          /\ bad' = IF ~(obs1 = seen /\ obs2 = seen)
                    THEN "NoReportOnOneSighting"
                    ELSE IF lastEv = "start" THEN "OneReportPerState"
                         ELSE bad
       \/ \* the send failed: nothing is marked
          /\ SendFails
          /\ UNCHANGED <<reported, lastEv, bad>>
    /\ UNCHANGED <<world, lockHolder, pc, seen, count, absent, obs,
                   lockWorld, obs1, obs2, steps>>

\* Report the end of a state, or the send fails and the next scan retries.
ReportEnd(s) ==
    /\ pc[s] = "observed"
    /\ EndDue
    /\ \/ /\ reported' = FALSE
          /\ lastEv' = "end"
          /\ bad' = IF ~(obs1 = NoneFp /\ obs2 = NoneFp)
                    THEN "NoEndOnOneAbsence" ELSE bad
       \/ /\ SendFails
          /\ UNCHANGED <<reported, lastEv, bad>>
    /\ UNCHANGED <<world, lockHolder, pc, seen, count, absent, obs,
                   lockWorld, obs1, obs2, steps>>

Release(s) == /\ pc[s] = "observed"
              /\ \/ (~StartDue /\ ~EndDue)
                 \/ SendFails
              /\ lockHolder' = "free"
              /\ pc' = [pc EXCEPT ![s] = "idle"]
              /\ UNCHANGED <<world, seen, count, reported, absent, obs,
                             lockWorld, obs1, obs2, lastEv, bad, steps>>

Next == \/ \E w \in Worlds : Change(w)
        \/ \E s \in Scanners : (Lock(s) \/ EarlyObserve(s) \/ Observe(s)
                               \/ Report(s) \/ ReportEnd(s) \/ Release(s))

Spec == Init /\ [][Next]_vars

TypeOK == /\ world \in Worlds
          /\ lockHolder \in Scanners \cup {"free"}
          /\ count \in 0..2
          /\ seen \in Worlds /\ reported \in BOOLEAN /\ absent \in 0..2

NoReportOnOneSighting == bad # "NoReportOnOneSighting"
NoEndOnOneAbsence == bad # "NoEndOnOneAbsence"
OneReportPerState == bad # "OneReportPerState"
OneHolder == lockHolder # "free" => pc[lockHolder] # "idle"
=============================================================================
