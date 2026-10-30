\* SPDX-License-Identifier: MIT
--------------------------- MODULE LaneRootfsTrace ---------------------------
(***************************************************************************)
(* Trace validation for the lane-rootfs sweep-lock model                  *)
(* (lane_rootfs_sweep_lock.tla): is a recorded run of lane_rootfs_extract's *)
(* lanes and sweepers a behavior of the model? The method is MergeTrace's  *)
(* (formal/README.md, "Trace validation"): each line selects one action of *)
(* SweepLockStep, constrained by the observation `last'` the model writes  *)
(* for it; no action is new or changed. The trace is valid iff some        *)
(* behavior consumes every line, and then TLC's search depth is the number *)
(* of lines plus one. README-lane-rootfs-sweep-lock.md, "Trace            *)
(* validation", has the events and the order the emitter must keep.        *)
(*                                                                         *)
(* A trace is the lines "DCFS-ROOTFS <trace> <json>" of one <trace>. The   *)
(* model's constants come from the lines: the actors (`a`, a pid as a      *)
(* string, so that the model's Tmp(a, k) is the real basename              *)
(* <k>.tmp.<pid>), the keys (`k`), the trash paths (`p`), and the trees,   *)
(* containers and lock files, each numbered by the first line that names   *)
(* it (`tree`, `c`, `lock`: the emitter's strings, "0" for none).          *)
(*                                                                         *)
(* One relaxation of the line order, and no other: the blocking flock(SH)  *)
(* is not inside the trace mutex, so its effect lies anywhere between the  *)
(* actor's lock_sh_attempt line and its lock_sh line. A key try that       *)
(* reports busy where the model's key is free may take a pending actor's   *)
(* lock_sh line first (T_EarlySH), if that line is the actor's next.       *)
(***************************************************************************)
EXTENDS lane_rootfs_sweep_lock, Json, IOUtils, TLC

Log == ndJsonDeserialize(IOEnv.DCFS_TRACE)
NumEvents == Len(Log)
Lines == 1..NumEvents

Has(e, f) == f \in DOMAIN e
Min(s) == CHOOSE i \in s : \A j \in s : i <= j

\* The fields each event must carry besides `ev` and `a`; a line without
\* them, or with another `ev`, is no event.
Schema == [
    lock_sh_attempt |-> {"k"}, lock_sh |-> {"k", "lock"},
    ensure_probe |-> {"k", "tree"}, extract_mkdir |-> {"tree"},
    extract |-> {"value", "tree"}, rename_publish |-> {"res", "tree"},
    loser_extract |-> {"value", "tree"}, loser_remove_final |-> {"tree"},
    use |-> {"tree"}, lock_ex_try |-> {"scope", "lock", "got"},
    old_trash_done |-> {}, mkdtemp |-> {"res"}, retire |-> {"e", "res"},
    retire_done |-> {}, release_ex |-> {"scope"}, pass_done |-> {},
    remove_trash_open |-> {"p", "c"},
    remove_trash_child |-> {"c", "e", "tree", "value"},
    remove_trash_rmdir |-> {"p", "res"}, own_trash_done |-> {},
    release_sh |-> {}, crash |-> {}]
IsEv(i, name) ==
    /\ Has(Log[i], "ev") /\ Has(Log[i], "a") /\ Log[i].ev = name
    /\ Schema[name] \subseteq DOMAIN Log[i]
IsOf(i, a, name) == IsEv(i, name) /\ Log[i].a = a

With(f) == {i \in Lines : Has(Log[i], f)}
Values(f) == {Log[i][f] : i \in With(f)}
\* An identity's number: the first line naming it in field f (one field
\* per kind, one per line, so two identities never share a number).
Numbers(f) ==
    [v \in Values(f) \ {"0"} |-> Min({i \in With(f) : Log[i][f] = v})]
TreeNum == Numbers("tree")
ContNum == Numbers("c")
LockNum == Numbers("lock")
Tree(v) == IF v = "0" THEN None ELSE TreeNum[v]
Cont(v) == IF v = "0" THEN None ELSE ContNum[v]

IsSweepTry(i) == IsEv(i, "lock_ex_try") /\ Log[i].scope = "sweep"

TraceActors == Values("a")
TraceKeys == Values("k")
TraceSweepers == {Log[i].a : i \in {j \in Lines : IsSweepTry(j)}}
TraceTrees == {TreeNum[v] : v \in DOMAIN TreeNum}
TraceContainers == {ContNum[v] : v \in DOMAIN ContNum}
\* The model needs a path; a trace without a sweep names none.
TracePaths == IF Values("p") = {} THEN {"-"} ELSE Values("p")
\* A key's lock is the lock its first line with a `lock` names; a key that
\* none names gets a number above every line's.
KeyLockLines(k) == {i \in With("lock") : Has(Log[i], "k") /\ Log[i].k = k}
TraceLocks == [k \in TraceKeys |->
    IF KeyLockLines(k) = {}
    THEN NumEvents + Min({i \in With("k") : Log[i].k = k})
    ELSE LockNum[Log[Min(KeyLockLines(k))].lock]]
SweepTries == {i \in With("lock") : IsSweepTry(i)}
\* Without a sweep, a number above every key's (those stop at 2 * NumEvents).
TraceSweepLock ==
    IF SweepTries = {} THEN 2 * NumEvents + 1
    ELSE LockNum[Log[Min(SweepTries)].lock]
TraceActorKeys == [a \in TraceActors |->
    {Log[i].k : i \in {j \in Lines : IsOf(j, a, "lock_sh")}}]
TraceTreeSupply == [a \in TraceActors |->
    {Tree(Log[i].tree) : i \in {j \in Lines : IsOf(j, a, "extract_mkdir")}}]
\* No bound but the trace's own length: every Ensure and sweep it shows.
TraceMax == NumEvents

VARIABLES
    l,        \* the next line, skipping those already taken
    early,    \* lock_sh lines taken before their place (T_EarlySH)
    attempt   \* the key of each actor's pending lock_sh_attempt, or ""

traceVars == <<sweepVars, l, early, attempt>>

E == Log[l]
A == E.a
Ev(name) == l <= NumEvents /\ IsEv(l, name)
\* The line after l that is not taken yet.
Next1 == l' = Min({i \in (l + 1)..(NumEvents + 1) : i \notin early})
Advance == Next1 /\ UNCHANGED <<early, attempt>>

TraceInit ==
    /\ SweepLockInit
    /\ l = 1 /\ early = {} /\ attempt = [a \in Actors |-> ""]

(***************************************************************************)
(* The lock_sh lines. The attempt is no model step; the SH is taken at the *)
(* lock_sh line, or earlier by T_EarlySH.                                   *)
(***************************************************************************)
T_Attempt ==
    /\ Ev("lock_sh_attempt") /\ actor[A].pc = "new" /\ attempt[A] = ""
    /\ attempt' = [attempt EXCEPT ![A] = E.k]
    /\ UNCHANGED <<sweepVars, early>>
    /\ Next1

T_LockSH ==
    /\ Ev("lock_sh") /\ attempt[A] = E.k /\ LockNum[E.lock] = Locks[E.k]
    /\ AcquireSH(A, E.k)
    /\ attempt' = [attempt EXCEPT ![A] = ""]
    /\ UNCHANGED early
    /\ Next1

\* Line l is a busy try of key k that the model's free key cannot explain;
\* actor b's attempt on k is pending and b's next line, j, is its lock_sh.
\* Its flock(SH) returned before the try: take line j now.
T_EarlySH ==
    /\ Ev("lock_ex_try") /\ E.scope = "key" /\ Has(E, "k") /\ E.got = FALSE
    /\ CanEX(E.k)
    /\ \E b \in Actors, j \in (l + 1)..NumEvents :
        /\ attempt[b] = E.k
        /\ \A i \in (l + 1)..(j - 1) : ~(Has(Log[i], "a") /\ Log[i].a = b)
        /\ IsOf(j, b, "lock_sh") /\ Log[j].k = E.k
        /\ LockNum[Log[j].lock] = Locks[E.k]
        /\ AcquireSH(b, E.k)
        /\ attempt' = [attempt EXCEPT ![b] = ""]
        /\ early' = early \cup {j}
    /\ UNCHANGED l

(***************************************************************************)
(* Ensure and use: EnsureStep's disjunct is the one whose observation is   *)
(* the line's.                                                              *)
(***************************************************************************)
T_Probe ==
    /\ Ev("ensure_probe") /\ actor[A].key = E.k
    /\ EnsureStep(A) /\ last' = <<"ensure_probe", A, Tree(E.tree)>>
    /\ Advance

T_Mkdir ==
    /\ Ev("extract_mkdir")
    /\ EnsureStep(A) /\ last' = <<"extract_mkdir", A, Tree(E.tree)>>
    /\ Advance

T_Extract ==
    /\ Ev("extract") /\ actor[A].pc \in {"place", "whole", "freeze"}
    /\ EnsureStep(A) /\ last' = <<"extract", A, E.value, Tree(E.tree)>>
    /\ Advance

T_Publish ==
    /\ Ev("rename_publish")
    /\ EnsureStep(A) /\ last' = <<"rename_publish", A, E.res, Tree(E.tree)>>
    /\ Advance

\* The loser's removal of its tmp: the model's Build of the loser's phases.
T_LoserExtract ==
    /\ Ev("loser_extract") /\ actor[A].pc \in {"loser", "loser_empty"}
    /\ EnsureStep(A) /\ last' = <<"extract", A, E.value, Tree(E.tree)>>
    /\ Advance

T_LoserFinal ==
    /\ Ev("loser_remove_final") /\ Tree(E.tree) = actor[A].tree
    /\ EnsureStep(A) /\ last' = <<"loser_remove_final", A>>
    /\ Advance

T_Use ==
    /\ Ev("use")
    /\ EnsureStep(A) /\ last' = <<"use", A, Tree(E.tree)>>
    /\ Advance

T_Release == Ev("release_sh") /\ ReleaseDependency(A) /\ Advance

(***************************************************************************)
(* The sweep.                                                               *)
(***************************************************************************)
T_TryGlobal ==
    /\ Ev("lock_ex_try") /\ E.scope = "sweep" /\ LockNum[E.lock] = SweepLock
    /\ TryGlobal(A)
    /\ last' = <<"lock_ex_try", A, "sweep", SweepLock, E.got>>
    /\ Advance

T_TryKey ==
    /\ Ev("lock_ex_try") /\ E.scope = "key" /\ Has(E, "k")
    /\ LockNum[E.lock] = Locks[E.k]
    /\ TryKey(A, E.k)
    /\ last' = <<"lock_ex_try", A, "key", E.k, Locks[E.k], E.got>>
    /\ Advance

T_OldDone == Ev("old_trash_done") /\ OldDone(A) /\ Advance

T_Mkdtemp ==
    /\ Ev("mkdtemp")
    /\ IF E.res = "success"
       THEN /\ Has(E, "p") /\ Has(E, "c")
            /\ E.p \in Paths /\ Cont(E.c) \in Containers
            /\ CreateTrash(A, E.p, Cont(E.c))
       ELSE E.res = "error_return" /\ CreateTrashFail(A)
    /\ Advance

\* What the model's Retire observes for the line's result.
RetireSeen ==
    CASE E.res = "ENOENT" -> <<"retire", A, E.e, "ENOENT">>
      [] E.res = "ENOTEMPTY" /\ Has(E, "c") ->
            <<"retire", A, E.e, Cont(E.c), "ENOTEMPTY">>
      [] E.res = "success" /\ Has(E, "c") /\ Has(E, "tree") ->
            <<"retire", A, E.e, Cont(E.c), Tree(E.tree), "success">>
      [] OTHER -> <<"malformed">>

T_Retire ==
    /\ Ev("retire") /\ E.e \in Entries
    /\ RetireEntry(A, E.e) /\ last' = RetireSeen
    /\ Advance

T_RetireDone == Ev("retire_done") /\ FinishRetire(A) /\ Advance

T_UnlockKey ==
    /\ Ev("release_ex") /\ E.scope = "key" /\ Has(E, "k")
    /\ E.k = actor[A].target /\ UnlockKey(A)
    /\ Advance

T_UnlockGlobal ==
    /\ Ev("release_ex") /\ E.scope = "sweep" /\ UnlockGlobal(A) /\ Advance

T_PassDone == Ev("pass_done") /\ PassDone(A) /\ Advance

T_OpenTrash ==
    /\ Ev("remove_trash_open") /\ E.p \in Paths
    /\ OpenOld(A, E.p) \/ OpenOwn(A)
    /\ last' = <<"remove_trash_open", A, E.p, Cont(E.c)>>
    /\ Advance

T_RemoveChild ==
    /\ Ev("remove_trash_child") /\ E.e \in Entries
    /\ RemoveTrashPart(A, E.e)
    /\ last' =
        <<"remove_trash_child", A, Cont(E.c), E.e, Tree(E.tree), E.value>>
    /\ Advance

T_RmdirTrash ==
    /\ Ev("remove_trash_rmdir")
    /\ RemoveTrashParent(A)
    /\ last' = IF E.res = "ENOENT"
               THEN <<"remove_trash_rmdir", A, E.p, "ENOENT">>
               ELSE IF Has(E, "c")
               THEN <<"remove_trash_rmdir", A, E.p, Cont(E.c), E.res>>
               ELSE <<"malformed">>
    /\ Advance

T_OwnDone == Ev("own_trash_done") /\ OwnDone(A) /\ Advance

\* A crash point is never inside the blocking flock(SH): a pending attempt
\* of the crashed actor took no lock.
T_Crash ==
    /\ Ev("crash") /\ CrashOwner(A)
    /\ attempt' = [attempt EXCEPT ![A] = ""]
    /\ UNCHANGED early
    /\ Next1

TraceNext ==
    \/ T_Attempt \/ T_LockSH \/ T_EarlySH
    \/ T_Probe \/ T_Mkdir \/ T_Extract \/ T_Publish \/ T_LoserExtract
    \/ T_LoserFinal \/ T_Use \/ T_Release
    \/ T_TryGlobal \/ T_TryKey \/ T_OldDone \/ T_Mkdtemp \/ T_Retire
    \/ T_RetireDone \/ T_UnlockKey \/ T_UnlockGlobal \/ T_PassDone
    \/ T_OpenTrash \/ T_RemoveChild \/ T_RmdirTrash \/ T_OwnDone \/ T_Crash
=============================================================================
