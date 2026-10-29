\* SPDX-License-Identifier: MIT
--------------------- MODULE lane_rootfs_sweep_lock ---------------------
(***************************************************************************)
(* Proposed sweep-lock protocol, README-lane-rootfs-sweep-lock.md. Reuse the *)
(* previously executed extractor/syscall actions, not its old sweep Step.   *)
(* Locks and SweepLock abstract successful persistent O_CREAT initialization *)
(* on an empty cache. They are distinct permanent inodes, NEVER unlinked.   *)
(* Tree and container identities remain fresh even when pathnames recur.    *)
(***************************************************************************)
EXTENDS lane_rootfs_mkdtemp

CONSTANTS SweepLock, ActorKeys, TreeSupply, MaxEnsures, MaxSweeps,
          BugNoGlobal

VARIABLES sweep, starts
sweepVars == <<vars, sweep, starts>>

ASSUME /\ SweepLock \in Nat \ {None}
       /\ SweepLock \notin {Locks[k] : k \in Keys}
       /\ ActorKeys \in [Actors -> SUBSET Keys]
       /\ TreeSupply \in [Actors -> SUBSET Trees]
       /\ MaxEnsures \in Nat /\ MaxSweeps \in Nat
       /\ BugNoGlobal \in BOOLEAN

IdleSweep == [phase |-> "idle", global |-> FALSE, count |-> 0,
              oldPaths |-> {}, keys |-> {}]
SweepLockInit ==
    /\ Init
    /\ sweep = [a \in Actors |-> IdleSweep]
    /\ starts = [a \in Actors |-> 0]

AcquireSH(a, k) ==
    /\ k \in ActorKeys[a] /\ starts[a] < MaxEnsures
    /\ LockSH(a, k)
    /\ starts' = [starts EXCEPT ![a] = @ + 1]
    /\ UNCHANGED sweep

(***************************************************************************)
(* Ensure:413-420,444,455,457,469-478, no runtime flock exists there yet.    *)
(* Fresh supply is a finite identity budget, not cyclic reuse or a state   *)
(* constraint. Exhaustion disables mkdir only, never a conflicting sweep.  *)
(***************************************************************************)
EnsureStep(a) ==
    /\ \/ Probe(a)
       \/ (\E t \in TreeSupply[a] : TmpMkdir(a, t))
       \/ Build(a, "place", "whole", "partial")
       \/ Build(a, "whole", "freeze", "whole")
       \/ Build(a, "freeze", "publish", "frozen")
       \/ Publish(a)
       \/ Build(a, "loser", "loser_empty", "partial")
       \/ Build(a, "loser_empty", "loser_final", "empty")
       \/ LoserFinal(a)
       \/ Use(a)
    /\ UNCHANGED <<sweep, starts>>

ReleaseDependency(a) ==
    /\ sweep[a].phase = "idle"
    /\ Release(a)
    /\ UNCHANGED <<sweep, starts>>

(***************************************************************************)
(* Proposed AcquireGlobalEX: one nonblocking try AFTER ensure/use. A busy   *)
(* attempt consumes this opportunity and returns to the lane, no wait or   *)
(* retry. The global OFD excludes sweepers only; CanEX still checks SH.     *)
(* oldPaths is a snapshot of trash names, not fresh-path history. Under EX  *)
(* no other valid participant can create/retire/remove trash during it.     *)
(***************************************************************************)
TryGlobal(a) ==
    /\ a \in Sweepers /\ actor[a].pc = "using"
    /\ sweep[a].phase = "idle" /\ sweep[a].count < MaxSweeps
    /\ LET free == \A b \in Actors : ~sweep[b].global
           got == free \/ BugNoGlobal IN
        /\ sweep' = [sweep EXCEPT
            ![a].count = @ + 1, ![a].global = got /\ ~BugNoGlobal,
            ![a].phase = IF got THEN "old" ELSE "idle",
            ![a].oldPaths = IF got
                THEN {p \in Paths : disk.path[p] # None} ELSE {},
            ![a].keys = IF got THEN Keys ELSE {}]
        /\ actor' = [actor EXCEPT
            ![a].pc = IF got THEN "cleanup" ELSE "using"]
        /\ last' = <<"lock_ex_try", a, "sweep", SweepLock, got>>
    /\ UNCHANGED <<disk, collision, starts>>

OpenOld(a, p) ==
    /\ sweep[a].phase = "old" /\ p \in sweep[a].oldPaths
    /\ OpenTrash(a, p)
    /\ sweep' = [sweep EXCEPT ![a].oldPaths = @ \ {p}]
    /\ UNCHANGED starts

OldDone(a) ==
    /\ sweep[a].phase = "old" /\ sweep[a].oldPaths = {}
    /\ actor[a].pc = "cleanup"
    /\ sweep' = [sweep EXCEPT ![a].phase = "pass"]
    /\ actor' = [actor EXCEPT ![a].pc = "mkdtemp"]
    /\ last' = <<"old_trash_done", a>>
    /\ UNCHANGED <<disk, collision, starts>>

CreateTrash(a, p, c) ==
    /\ Mkdtemp(a, p, c)
    /\ UNCHANGED <<sweep, starts>>

CreateTrashFail(a) ==
    /\ MkdtempFail(a)
    /\ sweep' = [sweep EXCEPT ![a].phase = "finish"]
    /\ UNCHANGED starts

(***************************************************************************)
(* Proposed TryKeyEX visits EVERY key at most once, including own current.  *)
(* Own SH makes that try busy; there is no special-case current skip. Each  *)
(* successful key EX snapshots its basenames while excluding all builders.  *)
(* Missing key is a normal ENOENT; missing tmp names are not enumerated.    *)
(***************************************************************************)
TryKey(a, k) ==
    /\ actor[a].pc = "try" /\ k \in sweep[a].keys
    /\ LET got == CanEX(k) IN
        /\ actor' = [actor EXCEPT ![a].target = k,
            ![a].ex = IF got THEN Locks[k] ELSE None,
            ![a].pc = IF got THEN "retire" ELSE "try",
            ![a].pending = IF got
                THEN {e \in Entries : EntryKey(e) = k /\
                          (e = k \/ disk.root[e] # None)} ELSE {}]
        /\ last' = <<"lock_ex_try", a, "key", k, Locks[k], got>>
    /\ sweep' = [sweep EXCEPT ![a].keys = @ \ {k}]
    /\ UNCHANGED <<disk, collision, starts>>

RetireEntry(a, e) ==
    /\ Retire(a, e)
    /\ UNCHANGED <<sweep, starts>>

FinishRetire(a) ==
    /\ RetireDone(a)
    /\ UNCHANGED <<sweep, starts>>

UnlockKey(a) ==
    /\ actor[a].pc = "unlock"
    /\ actor' = [actor EXCEPT ![a].pc = "try", ![a].ex = None]
    /\ last' = <<"release_ex", a, "key">>
    /\ UNCHANGED <<disk, collision, sweep, starts>>

PassDone(a) ==
    /\ actor[a].pc = "try" /\ sweep[a].keys = {}
    /\ actor' = [actor EXCEPT ![a].pc = "cleanup"]
    /\ sweep' = [sweep EXCEPT ![a].phase = "own"]
    /\ last' = <<"pass_done", a>>
    /\ UNCHANGED <<disk, collision, starts>>

OpenOwn(a) ==
    /\ sweep[a].phase = "own"
    /\ OpenTrash(a, actor[a].ownPath)
    /\ UNCHANGED <<sweep, starts>>

RemoveTrashPart(a, e) ==
    /\ RemovePart(a, e)
    /\ UNCHANGED <<sweep, starts>>

(***************************************************************************)
(* Recursive cleanup only calls final rmdir after its OPENED directory is  *)
(* empty, not before visiting its children. The actual path-based rmdir    *)
(* still resolves the current pathname: no hidden dirfd repair. With the  *)
(* global-lock mutation it may reach a replaced, nonempty parent.          *)
(***************************************************************************)
RemoveTrashParent(a) ==
    /\ actor[a].pc = "remove"
    /\ \A e \in Entries :
        disk.child[actor[a].removeContainer][e] = None
    /\ RmdirTrash(a)
    /\ UNCHANGED <<sweep, starts>>

OwnDone(a) ==
    /\ sweep[a].phase = "own" /\ actor[a].pc = "cleanup"
    /\ disk.path[actor[a].ownPath] = None
    /\ actor' = [actor EXCEPT ![a].pc = "using"]
    /\ sweep' = [sweep EXCEPT ![a].phase = "finish"]
    /\ last' = <<"own_trash_done", a>>
    /\ UNCHANGED <<disk, collision, starts>>

UnlockGlobal(a) ==
    /\ sweep[a].phase = "finish"
    /\ sweep' = [sweep EXCEPT ![a].phase = "idle", ![a].global = FALSE]
    /\ last' = <<"release_ex", a, "sweep", SweepLock>>
    /\ UNCHANGED <<disk, actor, collision, starts>>

(***************************************************************************)
(* Crash is last-close for this modeled independent dependency/OFD owner.  *)
(* It NEVER drops another actor's OFD. A surviving inherited child must map *)
(* to the still-live dependency owner, not to this Crash action; see README.*)
(* Disk survives, including partially removed trash. Rename remains atomic *)
(* before OR after crash. Restart/own-PID stale-tmp cleanup is not modeled. *)
(***************************************************************************)
CrashOwner(a) ==
    /\ Crash(a)
    /\ sweep' = [sweep EXCEPT ![a].phase = "idle", ![a].global = FALSE]
    /\ UNCHANGED starts

SweepLockStep(a) ==
    \/ (\E k \in Keys : AcquireSH(a, k) \/ TryKey(a, k))
    \/ EnsureStep(a) \/ ReleaseDependency(a) \/ TryGlobal(a)
    \/ (\E p \in Paths : OpenOld(a, p)) \/ OldDone(a)
    \/ (\E p \in Paths, c \in Containers : CreateTrash(a, p, c))
    \/ CreateTrashFail(a) \/ (\E e \in Entries : RetireEntry(a, e))
    \/ FinishRetire(a) \/ UnlockKey(a) \/ PassDone(a) \/ OpenOwn(a)
    \/ (\E e \in Entries : RemoveTrashPart(a, e)) \/ RemoveTrashParent(a)
    \/ OwnDone(a) \/ UnlockGlobal(a) \/ CrashOwner(a)
SweepLockNext == \E a \in Actors : SweepLockStep(a)
SweepLockSpec == SweepLockInit /\ [][SweepLockNext]_sweepVars

(***************************************************************************)
(* last is an output-only observation. Dead actors have zero OFD references *)
(* and no future action; their saved locals cannot affect any transition or *)
(* safety predicate. Keep ALL disk identities, live locals, and collision  *)
(* history in this safety-only quotient. Trace checking must use no VIEW.  *)
(***************************************************************************)
SafetyView == <<disk,
    [a \in Actors |-> IF actor[a].pc = "dead" THEN "dead" ELSE actor[a]],
    collision,
    [a \in Actors |-> IF actor[a].pc = "dead" THEN "dead" ELSE sweep[a]],
    starts>>

UsingPcs == {"using", "mkdtemp", "try", "retire", "unlock",
             "cleanup", "remove"}
BuildPcs == {"place", "whole", "freeze", "publish"}
HasDependency(a) == actor[a].pc \in UsingPcs \cup {"ready"}

SweepLockTypeOK ==
    /\ TypeOK
    /\ starts \in [Actors -> 0..MaxEnsures]
    /\ DOMAIN sweep = Actors
    /\ \A a \in Actors :
        /\ sweep[a].phase \in {"idle", "old", "pass", "own", "finish"}
        /\ sweep[a].global \in BOOLEAN
        /\ sweep[a].count \in 0..MaxSweeps
        /\ sweep[a].oldPaths \subseteq Paths
        /\ sweep[a].keys \subseteq Keys
PublishedKeyWholeFrozen == PublishedWholeFrozen
DependencyNeverObservesPartial == \A a \in Actors :
    HasDependency(a) =>
        /\ actor[a].tree # None
        /\ disk.body[actor[a].tree] = "frozen"
        /\ disk.root[actor[a].key] = actor[a].tree
HeldDependencyTreeNeverRemoved == \A a \in Actors :
    actor[a].pc \in BuildPcs =>
        /\ disk.root[Tmp(a, actor[a].key)] = actor[a].tree
        /\ disk.body[actor[a].tree] \notin {"unused", "gone"}
CurrentKeySurvivesAllSweeps == \A a \in Sweepers :
    HasDependency(a) => disk.root[actor[a].key] = actor[a].tree
GlobalSweepExclusive ==
    Cardinality({a \in Actors : sweep[a].global}) <= 1
=============================================================================
