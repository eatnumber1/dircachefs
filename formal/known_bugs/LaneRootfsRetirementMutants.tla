\* SPDX-License-Identifier: MIT
------------------- MODULE LaneRootfsRetirementMutants -------------------
(***************************************************************************)
(* Diagnostic variants of the proposed sweep contract, not runtime changes. *)
(* Keep the baseline module byte-for-byte intact. "none" selects its exact  *)
(* Next; other values replace only retirement or busy-key tmp selection.    *)
(***************************************************************************)
EXTENDS MClaneRootfs

CONSTANT Mutation
ASSUME Mutation \in {"none", "inplace", "tmp"}

(***************************************************************************)
(* RemoveTree:370-375 / RemoveContents:113-133 first makes a named directory *)
(* writable and removes children, BEFORE final rmdir. Calling it on the key *)
(* instead of atomically renaming to trash leaves a partial published key,  *)
(* even under correct global/key EX and with no SH on that key. Each body   *)
(* boundary admits CrashOwner; this is not an atomic recursive deletion.   *)
(***************************************************************************)
InPlaceEntry(a, e) ==
    /\ actor[a].pc = "retire" /\ e \in actor[a].pending /\ e \in Keys
    /\ sweep[a].global /\ actor[a].ex = Locks[e]
    /\ LET t == disk.root[e] IN
        /\ t # None
        /\ disk' = [disk EXCEPT
            !.body[t] = CASE @ = "empty" -> "gone"
                         [] @ = "partial" -> "empty"
                         [] OTHER -> "partial",
            !.root[e] = IF disk.body[t] = "empty" THEN None ELSE t]
        /\ actor' = [actor EXCEPT ![a].pending =
            IF disk.body[t] = "empty" THEN @ \ {e} ELSE @]
        /\ last' = <<"remove_inplace", a, e, t, disk'.body[t]>>
    /\ UNCHANGED <<collision, sweep, starts>>

RetirementEntry(a, e) ==
    IF Mutation = "inplace" /\ e \in Keys /\ disk.root[e] # None
    THEN InPlaceEntry(a, e) ELSE RetireEntry(a, e)

(***************************************************************************)
(* Proposed TryKey must skip ALL basenames on busy, including K.tmp.pid.    *)
(* The faulty tmp-only bypass actually enters retirement without key EX;   *)
(* merely changing RetireEntry would never reach this operation. Published *)
(* keys still require ordinary TryKey/EX. Global EX and builder SH remain.  *)
(***************************************************************************)
RetirementTryKey(a, k) ==
    LET tmps == {e \in Entries \ Keys : EntryKey(e) = k /\
                                             disk.root[e] # None} IN
    IF Mutation = "tmp" /\ ~CanEX(k) /\ tmps # {}
    THEN /\ actor[a].pc = "try" /\ k \in sweep[a].keys
         /\ sweep[a].global
         /\ actor' = [actor EXCEPT ![a].target = k, ![a].ex = None,
                        ![a].pc = "retire", ![a].pending = tmps]
         /\ sweep' = [sweep EXCEPT ![a].keys = @ \ {k}]
         /\ last' = <<"lock_ex_busy_tmp_bypass", a, k, Locks[k]>>
         /\ UNCHANGED <<disk, collision, starts>>
    ELSE TryKey(a, k)

(***************************************************************************)
(* Same action set as SweepLockStep, replacing just its two named actions.  *)
(* No SH lifetime, Ensure, publish, trash cleanup or crash rule is changed. *)
(***************************************************************************)
RetirementStep(a) ==
    \/ (\E k \in Keys : AcquireSH(a, k) \/ RetirementTryKey(a, k))
    \/ EnsureStep(a) \/ ReleaseDependency(a) \/ TryGlobal(a)
    \/ (\E p \in Paths : OpenOld(a, p)) \/ OldDone(a)
    \/ (\E p \in Paths, c \in Containers : CreateTrash(a, p, c))
    \/ CreateTrashFail(a) \/ (\E e \in Entries : RetirementEntry(a, e))
    \/ FinishRetire(a) \/ UnlockKey(a) \/ PassDone(a) \/ OpenOwn(a)
    \/ (\E e \in Entries : RemoveTrashPart(a, e)) \/ RemoveTrashParent(a)
    \/ OwnDone(a) \/ UnlockGlobal(a) \/ CrashOwner(a)
RetirementNext == IF Mutation = "none" THEN SweepLockNext
                  ELSE \E a \in Actors : RetirementStep(a)
=============================================================================
