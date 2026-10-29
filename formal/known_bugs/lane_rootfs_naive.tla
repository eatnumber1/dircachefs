\* SPDX-License-Identifier: MIT
------------------------- MODULE lane_rootfs_naive -------------------------
(***************************************************************************)
(* Initial counterexample model, NOT the implementation or the fixed F289  *)
(* contract. README-lane-rootfs.md records the source/proposal distinction. *)
(* Resolve opens a tree; flock later locks that inode, not the key pathname.*)
(* A sweep has distinct select, EX|NB, chmod, child unlink, root unlink and *)
(* unlock steps. No guard tests the invariants this model is meant to break.*)
(*                                                                         *)
(* Scope deliberately stops at the resolve/lock and recursive-delete races.*)
(* Initial published trees are whole and frozen. Republish abstracts a     *)
(* completed Ensure; extraction, tmp ownership and progress remain pending.*)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Lanes, Sweepers, Keys, Trees, Initial

(***************************************************************************)
(* The two-key checking seed, not a restriction on the parameterized model. *)
(***************************************************************************)
InitialTrees == [k \in Keys |-> IF k = "a" THEN 1 ELSE 2]

None == 0
Actors == Lanes \cup Sweepers
Finals == {"done", "dead"}
LanePcs == {"new", "resolved", "locked", "using"} \cup Finals
SweepPcs == {"new", "selected", "exclusive", "writable", "partial",
             "unlinked"} \cup Finals
Bodies == {"unused", "frozen", "writable", "partial", "gone"}

ASSUME /\ Lanes \cap Sweepers = {}
       /\ None \notin Trees
       /\ Initial \in [Keys -> Trees]
       /\ \A k, j \in Keys : Initial[k] = Initial[j] => k = j

VARIABLES named, body, pc, key, ref, current, shared, exclusive, removed
vars == <<named, body, pc, key, ref, current, shared, exclusive, removed>>

Init ==
    /\ named = Initial
    /\ body = [t \in Trees |->
                   IF t \in {Initial[k] : k \in Keys}
                   THEN "frozen" ELSE "unused"]
    /\ pc = [a \in Actors |-> "new"]
    /\ key = [a \in Actors |-> CHOOSE k \in Keys : TRUE]
    /\ ref = [a \in Actors |-> None]
    /\ current = [s \in Sweepers |-> CHOOSE k \in Keys : TRUE]
    /\ shared = [l \in Lanes |-> None]
    /\ exclusive = [s \in Sweepers |-> None]
    /\ removed = {}

HasExclusive(t) == \E s \in Sweepers : exclusive[s] = t
HasShared(t) == \E l \in Lanes : shared[l] = t

(***************************************************************************)
(* Proposed naive lane acquisition, not lane_sandbox.cc's actual Resolve   *)
(* (which returns a path and has no rootfs flock at all). The early open is *)
(* intentionally retained: an open directory can outlive its unlinked name.*)
(***************************************************************************)
Resolve(l, k) ==
    /\ pc[l] = "new" /\ named[k] # None
    /\ key' = [key EXCEPT ![l] = k]
    /\ ref' = [ref EXCEPT ![l] = named[k]]
    /\ pc' = [pc EXCEPT ![l] = "resolved"]
    /\ UNCHANGED <<named, body, current, shared, exclusive, removed>>

SharedLock(l) ==
    /\ pc[l] = "resolved" /\ ~HasExclusive(ref[l])
    /\ shared' = [shared EXCEPT ![l] = ref[l]]
    /\ pc' = [pc EXCEPT ![l] = "locked"]
    /\ UNCHANGED <<named, body, key, ref, current, exclusive, removed>>

Use(l) ==
    /\ pc[l] = "locked"
    /\ pc' = [pc EXCEPT ![l] = "using"]
    /\ UNCHANGED <<named, body, key, ref, current, shared, exclusive, removed>>

LaneUnlock(l) ==
    /\ pc[l] = "using"
    /\ shared' = [shared EXCEPT ![l] = None]
    /\ pc' = [pc EXCEPT ![l] = "done"]
    /\ UNCHANGED <<named, body, key, ref, current, exclusive, removed>>

(***************************************************************************)
(* Proposed sweep after ensure: current belongs to THIS operation. Another *)
(* sweep may have a different current key. Selection is not the flock, and *)
(* chmod is not recursive unlink. RemoveContents:115-132 of the actual      *)
(* extractor supplies the latter separation, but no source sweep exists.  *)
(***************************************************************************)
Select(s, c, k) ==
    /\ pc[s] = "new" /\ c # k /\ named[c] # None /\ named[k] # None
    /\ current' = [current EXCEPT ![s] = c]
    /\ key' = [key EXCEPT ![s] = k]
    /\ ref' = [ref EXCEPT ![s] = named[k]]
    /\ pc' = [pc EXCEPT ![s] = "selected"]
    /\ UNCHANGED <<named, body, shared, exclusive, removed>>

ExclusiveTry(s) ==
    /\ pc[s] = "selected"
    /\ ~HasShared(ref[s]) /\ ~HasExclusive(ref[s])
    /\ exclusive' = [exclusive EXCEPT ![s] = ref[s]]
    /\ pc' = [pc EXCEPT ![s] = "exclusive"]
    /\ UNCHANGED <<named, body, key, ref, current, shared, removed>>

ExclusiveSkip(s) ==
    /\ pc[s] = "selected"
    /\ HasShared(ref[s]) \/ HasExclusive(ref[s])
    /\ pc' = [pc EXCEPT ![s] = "done"]
    /\ UNCHANGED <<named, body, key, ref, current, shared, exclusive, removed>>

Chmod(s) ==
    /\ pc[s] = "exclusive"
    /\ body' = [body EXCEPT ![ref[s]] = "writable"]
    /\ pc' = [pc EXCEPT ![s] = "writable"]
    /\ UNCHANGED <<named, key, ref, current, shared, exclusive, removed>>

RemoveChild(s) ==
    /\ pc[s] = "writable"
    /\ body' = [body EXCEPT ![ref[s]] = "partial"]
    /\ pc' = [pc EXCEPT ![s] = "partial"]
    /\ UNCHANGED <<named, key, ref, current, shared, exclusive, removed>>

UnlinkRoot(s) ==
    /\ pc[s] = "partial"
    /\ named' = [named EXCEPT ![key[s]] =
                      IF @ = ref[s] THEN None ELSE @]
    /\ body' = [body EXCEPT ![ref[s]] = "gone"]
    /\ removed' = removed \cup {<<s, key[s], ref[s], current[s]>>}
    /\ pc' = [pc EXCEPT ![s] = "unlinked"]
    /\ UNCHANGED <<key, ref, current, shared, exclusive>>

SweepUnlock(s) ==
    /\ pc[s] = "unlinked"
    /\ exclusive' = [exclusive EXCEPT ![s] = None]
    /\ pc' = [pc EXCEPT ![s] = "done"]
    /\ UNCHANGED <<named, body, key, ref, current, shared, removed>>

(***************************************************************************)
(* A fresh tree identity, never a reused pathname-as-lock. This abstracts   *)
(* ONLY successful whole/frozen publication at Ensure:469-471. It does not *)
(* stand for an entire extractor action in a future emitted trace.         *)
(***************************************************************************)
Republish(k, t) ==
    /\ named[k] = None /\ body[t] = "unused"
    /\ named' = [named EXCEPT ![k] = t]
    /\ body' = [body EXCEPT ![t] = "frozen"]
    /\ UNCHANGED <<pc, key, ref, current, shared, exclusive, removed>>

(***************************************************************************)
(* Process exit, at EVERY nonfinal lane/sweep phase, including before the   *)
(* first operation. All this actor's locks release; on-disk partial trees   *)
(* remain. No child inherits an OFD here. This is NOT power-loss recovery,  *)
(* fsync ordering, filesystem atomicity of recursive removal or torn writes.*)
(***************************************************************************)
Crash(a) ==
    /\ pc[a] \notin Finals
    /\ pc' = [pc EXCEPT ![a] = "dead"]
    /\ shared' = [l \in Lanes |-> IF l = a THEN None ELSE shared[l]]
    /\ exclusive' = [s \in Sweepers |-> IF s = a THEN None ELSE exclusive[s]]
    /\ UNCHANGED <<named, body, key, ref, current, removed>>

NextNoCrash ==
    \/ \E l \in Lanes :
           (\E k \in Keys : Resolve(l, k)) \/ SharedLock(l) \/ Use(l)
           \/ LaneUnlock(l)
    \/ \E s \in Sweepers :
           (\E c, k \in Keys : Select(s, c, k))
           \/ ExclusiveTry(s) \/ ExclusiveSkip(s) \/ Chmod(s)
           \/ RemoveChild(s) \/ UnlinkRoot(s) \/ SweepUnlock(s)
    \/ \E k \in Keys, t \in Trees : Republish(k, t)

Next == NextNoCrash \/ (\E a \in Actors : Crash(a))

Spec == Init /\ [][Next]_vars
NoCrashSpec == Init /\ [][NextNoCrash]_vars

TypeOK ==
    /\ named \in [Keys -> Trees \cup {None}]
    /\ body \in [Trees -> Bodies]
    /\ pc \in [Actors -> LanePcs \cup SweepPcs]
    /\ \A l \in Lanes : pc[l] \in LanePcs
    /\ \A s \in Sweepers : pc[s] \in SweepPcs
    /\ key \in [Actors -> Keys] /\ current \in [Sweepers -> Keys]
    /\ ref \in [Actors -> Trees \cup {None}]
    /\ shared \in [Lanes -> Trees \cup {None}]
    /\ exclusive \in [Sweepers -> Trees \cup {None}]
    /\ removed \subseteq Sweepers \X Keys \X Trees \X Keys

LaneNeverObservesPartial ==
    \A l \in Lanes : pc[l] = "using" =>
        /\ named[key[l]] = ref[l]
        /\ body[ref[l]] = "frozen"

ExistingKeyWhole ==
    \A k \in Keys : named[k] # None =>
        body[named[k]] \in {"frozen", "writable"}

TreeWithHolderNeverRemoved ==
    \A l \in Lanes : shared[l] # None =>
        body[shared[l]] \notin {"partial", "gone"}

SweeperCurrentNotRemoved == \A r \in removed : r[2] # r[4]

LocksExclude ==
    /\ \A l \in Lanes, s \in Sweepers :
           shared[l] # None => shared[l] # exclusive[s]
    /\ \A s, u \in Sweepers :
           s # u /\ exclusive[s] # None => exclusive[s] # exclusive[u]
=============================================================================
