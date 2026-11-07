\* SPDX-License-Identifier: MIT
-------------------------- MODULE liveness_scan --------------------------
(***************************************************************************)
(* The dedup of the liveness scan (tools/agents/liveness_scan.py,          *)
(* docs/plan/notes/liveness-scan-2026-11-07.md) for one (foreman,          *)
(* predicate): Scanners run at once, as senders and turn ends do. A scan   *)
(* takes the ledger lock, observes the world (the fingerprint of the       *)
(* finding, or "none"), updates the ledger and, when the finding is        *)
(* confirmed, reports it and applies the remedy; it then releases the      *)
(* lock. The world changes at any time.                                    *)
(*                                                                         *)
(* A finding is confirmed at its second consecutive sighting of the same   *)
(* fingerprint (count 2), reported only if it is not already reported as   *)
(* this fingerprint, and a "none" observation clears the entry. A report   *)
(* is marked in the ledger only when its send succeeded (SendFails).       *)
(*                                                                         *)
(* Checked: a report or remedy never follows a single sighting             *)
(* (NoReportOnOneSighting); a fingerprint is reported at most once between *)
(* two observations that differ from it (OneReportPerEpisode); a failed    *)
(* send ends the scan and is retried by the next one.                     *)
(* Bug = "observeBeforeLock" reads the world before taking the lock, so    *)
(* a stale observation can confirm after the state cleared; the invariant  *)
(* NoReportOnOneSighting catches it (control). Bug = "noClear" never       *)
(* clears the entry (not checked: it is a liveness gap, kept as a note).   *)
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
          reported,     \* ledger: the fingerprint last reported, or none
          obs,          \* per scanner: what it observed this scan
          lockWorld,    \* ghost: the world when the scanner took the lock
          obs1, obs2,   \* ghost: the last two true observations
          diffSince,    \* ghost: an observation differing from lastRep
                        \* since the last report
          lastRep,      \* ghost: the last reported fingerprint
          bad,          \* ghost: a violation, with its name
          steps         \* ghost: the world changes so far

vars == <<world, lockHolder, pc, seen, count, reported, obs, lockWorld,
          obs1, obs2, diffSince, lastRep, bad, steps>>

Init == /\ world = NoneFp
        /\ lockHolder = "free"
        /\ pc = [s \in Scanners |-> "idle"]
        /\ seen = NoneFp
        /\ count = 0
        /\ reported = NoneFp
        /\ obs = [s \in Scanners |-> NoneFp]
        /\ lockWorld = [s \in Scanners |-> NoneFp]
        /\ obs1 = NoneFp
        /\ obs2 = NoneFp
        /\ diffSince = TRUE
        /\ lastRep = NoneFp
        /\ bad = "ok"
        /\ steps = 0

Change(w) == /\ steps < MaxSteps
             /\ world' = w
             /\ steps' = steps + 1
             /\ UNCHANGED <<lockHolder, pc, seen, count, reported, obs,
                            lockWorld, obs1, obs2, diffSince, lastRep, bad>>

\* Take the lock; the correct scan observes while holding it.
Lock(s) == /\ pc[s] = "idle"
           /\ lockHolder = "free"
           /\ lockHolder' = s
           /\ pc' = [pc EXCEPT ![s] = "held"]
           /\ obs' = IF Bug = "observeBeforeLock" THEN obs ELSE
                        [obs EXCEPT ![s] = world]
           /\ lockWorld' = [lockWorld EXCEPT ![s] = world]
           /\ UNCHANGED <<world, seen, count, reported, obs1, obs2,
                          diffSince, lastRep, bad, steps>>

\* The buggy scan observed before it queued for the lock.
EarlyObserve(s) == /\ Bug = "observeBeforeLock"
                   /\ pc[s] = "idle"
                   /\ obs' = [obs EXCEPT ![s] = world]
                   /\ UNCHANGED <<world, lockHolder, pc, seen, count,
                                  reported, lockWorld, obs1, obs2,
                                  diffSince, lastRep, bad, steps>>

\* Update the ledger from the observation.
Observe(s) ==
    LET o == obs[s]
        newCount == IF o = NoneFp THEN 0
                    ELSE IF o = seen THEN (IF count >= 2 THEN 2 ELSE count + 1) ELSE 1
    IN /\ pc[s] = "held"
       /\ lockHolder = s
       /\ seen' = o
       /\ count' = newCount
       /\ reported' = IF o = NoneFp /\ Bug # "noClear" THEN NoneFp
                       ELSE reported
       /\ obs1' = lockWorld[s]
       /\ obs2' = obs1
       /\ diffSince' = (diffSince \/ lockWorld[s] # lastRep)
       /\ pc' = [pc EXCEPT ![s] = "observed"]
       /\ UNCHANGED <<world, lockHolder, obs, lockWorld, lastRep, bad,
                      steps>>

\* Confirmed and not yet reported: report (and remedy), or the send fails.
Report(s) ==
    /\ pc[s] = "observed"
    /\ seen # NoneFp
    /\ count >= 2
    /\ reported # seen
    /\ \/ \* the send succeeded
          /\ reported' = seen
          /\ lastRep' = seen
          /\ diffSince' = FALSE
          /\ bad' = IF ~(obs1 = seen /\ obs2 = seen)
                    THEN "NoReportOnOneSighting"
                    ELSE IF lastRep = seen /\ ~diffSince
                         THEN "OneReportPerEpisode"
                         ELSE bad
       \/ \* the send failed: nothing is marked, the next scan retries
          /\ SendFails
          /\ UNCHANGED <<reported, lastRep, diffSince, bad>>
    /\ UNCHANGED <<world, lockHolder, pc, seen, count, obs, lockWorld,
                   obs1, obs2, steps>>

Release(s) == /\ pc[s] = "observed"
              /\ \/ seen = NoneFp \/ count < 2 \/ reported = seen
                 \/ SendFails
              /\ lockHolder' = "free"
              /\ pc' = [pc EXCEPT ![s] = "idle"]
              /\ UNCHANGED <<world, seen, count, reported, obs, lockWorld,
                             obs1, obs2, diffSince, lastRep, bad, steps>>

Next == \/ \E w \in Worlds : Change(w)
        \/ \E s \in Scanners : (Lock(s) \/ EarlyObserve(s) \/ Observe(s)
                               \/ Report(s) \/ Release(s))

Spec == Init /\ [][Next]_vars

TypeOK == /\ world \in Worlds
          /\ lockHolder \in Scanners \cup {"free"}
          /\ count \in 0..2
          /\ seen \in Worlds /\ reported \in Worlds

NoReportOnOneSighting == bad # "NoReportOnOneSighting"
OneReportPerEpisode == bad # "OneReportPerEpisode"
OneHolder == lockHolder # "free" => pc[lockHolder] # "idle"
=============================================================================
