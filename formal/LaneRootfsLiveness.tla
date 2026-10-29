\* SPDX-License-Identifier: MIT
------------------------ MODULE LaneRootfsLiveness ------------------------
(***************************************************************************)
(* Stabilized suffix of README-lane-rootfs-sweep-lock.md, not a replacement *)
(* for its empty-cache crash-enabled safety graph. All filesystem/lock work *)
(* below reuses that protocol. Seed is an explicit admissible crash aftermath.*)
(***************************************************************************)
EXTENDS MClaneRootfs

Garbage == {1, 3, 4}
SeedActor == [pc |-> "new", key |-> "b", sh |-> None, ex |-> None,
    opens |-> 0, tree |-> None, ownPath |-> "trash.P", ownContainer |-> None,
    target |-> "b", pending |-> {}, removePath |-> "trash.P",
    removeContainer |-> None]

(***************************************************************************)
(* Labels: 1 old published a, 2 stable current b, 3 crashed builder o's tmp, *)
(* 4 crashed builder c's partly removed trash, container 1. h still holds a. *)
(* Construction: publish a/b under SH, crash o during placement, retire c's *)
(* tmp under a's EX before h acquires SH, remove one child phase, crash the *)
(* cleaner. These are baseline Build/Retire/RemovePart/CrashOwner effects.   *)
(***************************************************************************)
SuffixInit ==
    /\ disk = [root |-> [e \in Entries |->
                   CASE e = "a" -> 1 [] e = "b" -> 2
                     [] e = Tmp("o", "a") -> 3 [] OTHER -> None],
        body |-> [t \in Trees |-> IF t \in {1, 2} THEN "frozen"
                                 ELSE "partial"],
        path |-> [p \in Paths |-> 1],
        child |-> [c \in Containers |-> [e \in Entries |->
                   IF c = 1 /\ e = Tmp("c", "a") THEN 4 ELSE None]],
        usedTrees |-> Trees, usedContainers |-> {1}]
    /\ actor = [a \in Actors |->
        CASE a = "h" -> [SeedActor EXCEPT !.pc = "using", !.key = "a",
                            !.sh = Locks["a"], !.tree = 1, !.opens = 1]
          [] a \in {"o", "c"} -> [SeedActor EXCEPT !.pc = "dead"]
          [] OTHER -> SeedActor]
    /\ sweep = [a \in Actors |-> IdleSweep]
    /\ starts = [a \in Actors |-> IF a = "h" THEN 1 ELSE 0]
    /\ collision = FALSE /\ last = <<"admissible_suffix">>

(***************************************************************************)
(* A separate future invocation, NOT a retry inside an actor operation. The *)
(* previous call released SH/global and cannot read its dead locals again.  *)
(* Erase invocation labels/counters only there; no tree identity is recycled.*)
(***************************************************************************)
NextInvocation(a) ==
    /\ actor[a].pc = "new" /\ starts[a] = 1 /\ sweep[a].count = 1
    /\ actor' = [actor EXCEPT ![a] = SeedActor]
    /\ sweep' = [sweep EXCEPT ![a] = IdleSweep]
    /\ starts' = [starts EXCEPT ![a] = 0]
    /\ UNCHANGED <<disk, collision, last>>

ContainerUnreachable(c) ==
    /\ \A p \in Paths : disk.path[p] # c
    /\ \A e \in Entries : disk.child[c][e] = None
    /\ \A a \in Actors : actor[a].ownContainer # c /\
                           actor[a].removeContainer # c
(***************************************************************************)
(* Alpha abstraction: only an unreachable, empty container with NO saved   *)
(* references can become fresh again. This is bookkeeping, never removal.  *)
(* Equality tests/guards on every reachable identity are unchanged. Choosing *)
(* a fresh concrete identity at its next Mkdtemp lifts each abstract reuse. *)
(***************************************************************************)
ForgetContainer(c) ==
    /\ c \in disk.usedContainers /\ ContainerUnreachable(c)
    /\ disk' = [disk EXCEPT !.usedContainers = @ \ {c}]
    /\ UNCHANGED <<actor, collision, last, sweep, starts>>
Forget == \E c \in Containers : ForgetContainer(c)

Opportunity(a) == AcquireSH(a, "b")
Local(a) ==
    \/ EnsureStep(a) \/ TryGlobal(a)
    \/ (sweep[a].count = 1 /\ ReleaseDependency(a))
    \/ NextInvocation(a)
    \/ (\E p \in Paths : OpenOld(a, p)) \/ OldDone(a)
    \/ (\E p \in Paths, c \in Containers : CreateTrash(a, p, c))
    \/ (\E k \in Keys : TryKey(a, k))
    \/ (\E e \in Entries : RetireEntry(a, e))
    \/ FinishRetire(a) \/ UnlockKey(a) \/ PassDone(a) \/ OpenOwn(a)
    \/ (\E e \in Entries : RemoveTrashPart(a, e))
    \/ RemoveTrashParent(a) \/ OwnDone(a) \/ UnlockGlobal(a)
SuffixNext == ReleaseDependency("h") \/ Forget \/
    (\E a \in Sweepers : Opportunity(a) \/ Local(a))
UnfairSuffix == SuffixInit /\ [][SuffixNext]_sweepVars

Collectible(t) == \A a \in Actors :
    actor[a].sh = None \/ actor[a].tree # t
Removed(t) ==
    /\ disk.body[t] = "gone"
    /\ \A e \in Entries : disk.root[e] # t
    /\ \A c \in Containers, e \in Entries : disk.child[c][e] # t
GenerationCollected == \A t \in Garbage : Collectible(t) ~> Removed(t)
CrashParentCollected == <> (disk.path["trash.P"] = None)
CleanupNeverExecutes == disk.body[4] # "gone"
LiveView == <<disk, actor, collision, sweep, starts>>
=============================================================================
