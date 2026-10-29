\* SPDX-License-Identifier: MIT
--------------------- MODULE lane_rootfs_trash_names ---------------------
(***************************************************************************)
(* Literal trash.K.pid interpretation of Main's approved rootfs sweep.      *)
(* This is a naming-obligation witness, NOT the full fixed protocol model.  *)
(* README-lane-rootfs.md explains the reachable on-disk seed and limits.    *)
(*                                                                         *)
(* Both sweepers have ensured Current under lifetime SH. Other is old,      *)
(* unheld, whole and frozen; its nonempty tmp trees are crashed extractors' *)
(* orphans. The lock identities are permanent and separate from tree IDs.   *)
(* Each rename is atomic. A failed rename preserves both source and target.*)
(* Retirement precedes unlock, which precedes any recursive trash removal. *)
(* No fresh destination suffix, extra cleanup under EX or retry is invented.*)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Sweepers, Pids, Keys, Current, Other, Trees, Initial, Orphans, Locks

(***************************************************************************)
(* Witness labels only: distinct PIDs 101/102 and lock inodes 11/12. Tree   *)
(* labels 1/2 match the two initial keys; no number is a production bound.  *)
(* Lock labels use integers like the absent sentinel so TLC can compare.   *)
(***************************************************************************)
WitnessPids == [s \in Sweepers |-> IF s = "s1" THEN 101 ELSE 102]
WitnessInitial == [k \in Keys |-> IF k = "a" THEN 1 ELSE 2]
WitnessLocks == [k \in Keys |-> IF k = "a" THEN 11 ELSE 12]

None == 0
Destinations == Keys \X {Pids[s] : s \in Sweepers}
Bodies == {"frozen", "partial", "empty", "gone"}
Pcs == {"try", "retire_key", "retire_tmp", "ready_unlock", "dead", "blocked"}

ASSUME /\ Current \in Keys /\ Other \in Keys /\ Current # Other
       /\ Initial \in [Keys -> Trees]
       /\ \A k, j \in Keys : Initial[k] = Initial[j] => k = j
       /\ Orphans \subseteq Trees \ {Initial[k] : k \in Keys}
       /\ None \notin Trees /\ None \notin {Locks[k] : k \in Keys}
       /\ \A k, j \in Keys : Locks[k] = Locks[j] => k = j

VARIABLES named, tmp, trash, body, pc, shared, exclusive, collision, outcome
vars == <<named, tmp, trash, body, pc, shared, exclusive, collision, outcome>>

Init ==
    /\ named = Initial
    /\ tmp = Orphans
    /\ trash = [d \in Destinations |-> None]
    /\ body = [t \in Trees |-> "frozen"]
    /\ pc = [s \in Sweepers |-> "try"]
    /\ shared = [s \in Sweepers |-> Locks[Current]]
    /\ exclusive = [s \in Sweepers |-> None]
    /\ collision = FALSE
    /\ outcome = "initial"

Destination(s) == <<Other, Pids[s]>>
CanLock ==
    /\ \A s \in Sweepers : shared[s] # Locks[Other]
    /\ \A s \in Sweepers : exclusive[s] # Locks[Other]

TryExclusive(s) ==
    /\ pc[s] = "try"
    /\ pc' = [pc EXCEPT ![s] = IF CanLock THEN "retire_key" ELSE "ready_unlock"]
    /\ exclusive' = [exclusive EXCEPT
                        ![s] = IF CanLock THEN Locks[Other] ELSE None]
    /\ outcome' = IF CanLock THEN "EX_success" ELSE "EX_busy"
    /\ UNCHANGED <<named, tmp, trash, body, shared, collision>>

(***************************************************************************)
(* PROPOSED sweep RetireKey: no tree is made writable at its published name.*)
(***************************************************************************)
RetireKey(s) ==
    /\ pc[s] = "retire_key" /\ named[Other] # None
    /\ trash[Destination(s)] = None
    /\ trash' = [trash EXCEPT ![Destination(s)] = named[Other]]
    /\ named' = [named EXCEPT ![Other] = None]
    /\ pc' = [pc EXCEPT ![s] = "retire_tmp"]
    /\ outcome' = "rename_key_success"
    /\ UNCHANGED <<tmp, body, shared, exclusive, collision>>

KeyAbsent(s) ==
    /\ pc[s] = "retire_key" /\ named[Other] = None
    /\ pc' = [pc EXCEPT ![s] = "retire_tmp"]
    /\ outcome' = "rename_key_ENOENT"
    /\ UNCHANGED <<named, tmp, trash, body, shared, exclusive, collision>>

(***************************************************************************)
(* PROPOSED sweep RetireTmp, one orphan per atomic rename under the same EX.*)
(* The literal destination omits tmp/source identity. Nonempty directory   *)
(* replacement fails (linux/fs/ext4/namei.c, ext4_rename); NOREPLACE would   *)
(* instead report EEXIST. Neither outcome retires this orphan. The monitor  *)
(* observes the failure; it is never a guard forbidding the offending call.*)
(***************************************************************************)
RetireTmp(s, t) ==
    /\ pc[s] = "retire_tmp" /\ t \in tmp
    /\ IF trash[Destination(s)] = None
       THEN /\ trash' = [trash EXCEPT ![Destination(s)] = t]
            /\ tmp' = tmp \ {t}
            /\ UNCHANGED <<pc, collision>>
            /\ outcome' = "rename_tmp_success"
       ELSE /\ collision' = TRUE
            /\ pc' = [pc EXCEPT ![s] = "blocked"]
            /\ outcome' = "rename_tmp_ENOTEMPTY"
            /\ UNCHANGED <<tmp, trash>>
    /\ UNCHANGED <<named, body, shared, exclusive>>

RetirementComplete(s) ==
    /\ pc[s] = "retire_tmp" /\ tmp = {}
    /\ pc' = [pc EXCEPT ![s] = "ready_unlock"]
    /\ outcome' = "retirement_complete"
    /\ UNCHANGED <<named, tmp, trash, body, shared, exclusive, collision>>

(***************************************************************************)
(* The prefix ends before unlock/removal. Main requires all these renames  *)
(* before EX release, then unlocked removal. This witness needs neither    *)
(* removal nor a new crash; no fictional atomic recursive delete is used.  *)
(***************************************************************************)
Crash(s) ==
    /\ pc[s] # "dead"
    /\ pc' = [pc EXCEPT ![s] = "dead"]
    /\ shared' = [shared EXCEPT ![s] = None]
    /\ exclusive' = [exclusive EXCEPT ![s] = None]
    /\ outcome' = "crash"
    /\ UNCHANGED <<named, tmp, trash, body, collision>>

Step(s) == TryExclusive(s) \/ RetireKey(s) \/ KeyAbsent(s)
           \/ RetirementComplete(s) \/ (\E t \in Trees : RetireTmp(s, t))
           \/ Crash(s)
Next == \E s \in Sweepers : Step(s)
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ named \in [Keys -> Trees \cup {None}]
    /\ tmp \subseteq Trees
    /\ trash \in [Destinations -> Trees \cup {None}]
    /\ body \in [Trees -> Bodies]
    /\ pc \in [Sweepers -> Pcs]
    /\ shared \in [Sweepers -> {Locks[Current], None}]
    /\ exclusive \in [Sweepers -> {Locks[Other], None}]
    /\ collision \in BOOLEAN
    /\ outcome \in {"initial", "EX_success", "EX_busy", "rename_key_success",
                    "rename_key_ENOENT", "rename_tmp_success",
                    "rename_tmp_ENOTEMPTY", "retirement_complete", "crash"}

PublishedWholeFrozen ==
    \A k \in Keys : named[k] # None => body[named[k]] = "frozen"
CurrentSurvives == named[Current] = Initial[Current]
LocksExclude == \A s, r \in Sweepers :
    exclusive[s] # None =>
        /\ exclusive[s] # shared[r]
        /\ (s # r => exclusive[s] # exclusive[r])
RetirementDestinationAvailable == ~collision
=============================================================================
