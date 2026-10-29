\* SPDX-License-Identifier: MIT
----------------------- MODULE lane_rootfs_mkdtemp -----------------------
(***************************************************************************)
(* Main's mkdtemp ruling, README-lane-rootfs.md. This is a diagnostic action *)
(* model, not the completed safety/liveness/trace model. The scenario runs  *)
(* from an empty filesystem; it never seeds a retired tree or stale path.  *)
(*                                                                         *)
(* mkdtemp(3), as supplied by Main: allocate an UNUSED pathname atomically, *)
(* creating a fresh directory identity. Deleted pathnames may be reused.    *)
(* Retirement here uses the specified destination PATH, not a retained     *)
(* directory descriptor. Other sweepers may remove active trash parents.  *)
(* No unique-path-history assumption, retry, or protection of own trash.   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS Actors, Sweepers, Keys, Trees, Containers, Paths, Locks

None == 0
Tmp(a, k) == k \o ".tmp." \o a
Entries == Keys \cup {Tmp(a, k) : a \in Actors, k \in Keys}
EntryKey(e) == CHOOSE k \in Keys :
    e = k \/ (\E a \in Actors : e = Tmp(a, k))
Bodies == {"unused", "empty", "partial", "whole", "frozen", "gone"}
Pcs == {"new", "probe", "mkdir", "place", "whole", "freeze", "publish",
        "loser", "loser_empty", "loser_final", "ready", "using", "mkdtemp",
        "try", "retire", "unlock", "cleanup", "remove", "dead"}

ASSUME /\ Actors # {} /\ Keys # {} /\ Paths # {}
       /\ Sweepers \subseteq Actors
       /\ None \notin Trees \cup Containers
       /\ Locks \in [Keys -> Nat \ {None}]
       /\ \A k, j \in Keys : Locks[k] = Locks[j] => k = j
       /\ \A a, b \in Actors, k, j \in Keys :
              Tmp(a, k) = Tmp(b, j) => a = b /\ k = j
       /\ Keys \cap {Tmp(a, k) : a \in Actors, k \in Keys} = {}

VARIABLES disk, actor, collision, last
vars == <<disk, actor, collision, last>>

Init ==
    /\ disk = [root |-> [e \in Entries |-> None],
                body |-> [t \in Trees |-> "unused"],
                path |-> [p \in Paths |-> None],
                child |-> [c \in Containers |-> [e \in Entries |-> None]],
                usedTrees |-> {}, usedContainers |-> {}]
    /\ actor = [a \in Actors |->
        [pc |-> "new", key |-> CHOOSE k \in Keys : TRUE,
         sh |-> None, ex |-> None, opens |-> 0, tree |-> None,
         ownPath |-> CHOOSE p \in Paths : TRUE, ownContainer |-> None,
         target |-> CHOOSE k \in Keys : TRUE, pending |-> {},
         removePath |-> CHOOSE p \in Paths : TRUE, removeContainer |-> None]]
    /\ collision = FALSE
    /\ last = <<"initial">>

CanSH(k) == \A a \in Actors : actor[a].ex # Locks[k]
CanEX(k) == \A a \in Actors :
    actor[a].sh # Locks[k] /\ actor[a].ex # Locks[k]

(***************************************************************************)
(* PROPOSED AcquireSH precedes Ensure. Each actor owns independent SH/EX    *)
(* OFDs; <<actor, opens, mode>> labels an acquisition. No inherited OFD is  *)
(* modeled here: crash is last-close for ONLY this actor, never another's. *)
(* Source Ensure:413-420,444,455,457,469-478 has no flock yet.              *)
(***************************************************************************)
LockSH(a, k) ==
    /\ actor[a].pc = "new" /\ CanSH(k)
    /\ actor' = [actor EXCEPT ![a].pc = "probe", ![a].key = k,
                   ![a].sh = Locks[k], ![a].opens = @ + 1]
    /\ last' = <<"lock_sh", a, k, Locks[k]>>
    /\ UNCHANGED <<disk, collision>>

Probe(a) ==
    /\ actor[a].pc = "probe"
    /\ LET t == disk.root[actor[a].key] IN
        /\ actor' = [actor EXCEPT ![a].tree = t,
                       ![a].pc = IF t = None THEN "mkdir" ELSE "ready"]
        /\ last' = <<"ensure_probe", a, t>>
    /\ UNCHANGED <<disk, collision>>

TmpMkdir(a, t) ==
    /\ actor[a].pc = "mkdir" /\ t \notin disk.usedTrees
    /\ disk.root[Tmp(a, actor[a].key)] = None
    /\ disk' = [disk EXCEPT !.usedTrees = @ \cup {t},
                  !.root[Tmp(a, actor[a].key)] = t, !.body[t] = "empty"]
    /\ actor' = [actor EXCEPT ![a].tree = t, ![a].pc = "place"]
    /\ last' = <<"extract_mkdir", a, t>>
    /\ UNCHANGED collision

(***************************************************************************)
(* One representative member, completion, then final directory freeze.    *)
(* These are separate crash boundaries, not an atomic whole extraction.   *)
(***************************************************************************)
Build(a, before, after, value) ==
    /\ actor[a].pc = before
    /\ disk' = [disk EXCEPT !.body[actor[a].tree] = value]
    /\ actor' = [actor EXCEPT ![a].pc = after]
    /\ last' = <<"extract", a, value, actor[a].tree>>
    /\ UNCHANGED collision

Publish(a) ==
    /\ actor[a].pc = "publish"
    /\ LET k == actor[a].key t == actor[a].tree IN
        IF disk.root[k] = None
        THEN /\ disk' = [disk EXCEPT !.root[k] = t,
                            !.root[Tmp(a, k)] = None]
             /\ actor' = [actor EXCEPT ![a].pc = "ready"]
             /\ last' = <<"rename_publish", a, "success", t>>
        ELSE /\ actor' = [actor EXCEPT ![a].pc = "loser"]
             /\ last' = <<"rename_publish", a, "EEXIST", disk.root[k]>>
             /\ UNCHANGED disk
    /\ UNCHANGED collision

LoserFinal(a) ==
    /\ actor[a].pc = "loser_final"
    /\ disk' = [disk EXCEPT !.body[actor[a].tree] = "gone",
                  !.root[Tmp(a, actor[a].key)] = None]
    /\ actor' = [actor EXCEPT ![a].pc = "ready",
                   ![a].tree = disk.root[actor[a].key]]
    /\ last' = <<"loser_remove_final", a>>
    /\ UNCHANGED collision

Use(a) ==
    /\ actor[a].pc = "ready"
    /\ actor' = [actor EXCEPT ![a].pc = "using"]
    /\ last' = <<"use", a, actor[a].tree>>
    /\ UNCHANGED <<disk, collision>>

Release(a) ==
    /\ actor[a].pc = "using"
    /\ actor' = [actor EXCEPT ![a].pc = "new", ![a].sh = None,
                   ![a].tree = None]
    /\ last' = <<"release_sh", a>>
    /\ UNCHANGED <<disk, collision>>

BeginSweep(a) ==
    /\ a \in Sweepers /\ actor[a].pc = "using"
    /\ actor' = [actor EXCEPT ![a].pc = "mkdtemp"]
    /\ last' = <<"begin_sweep", a>>
    /\ UNCHANGED <<disk, collision>>

Mkdtemp(a, p, c) ==
    /\ actor[a].pc = "mkdtemp" /\ disk.path[p] = None
    /\ c \notin disk.usedContainers
    /\ disk' = [disk EXCEPT !.path[p] = c, !.usedContainers = @ \cup {c}]
    /\ actor' = [actor EXCEPT ![a].pc = "try", ![a].ownPath = p,
                   ![a].ownContainer = c]
    /\ last' = <<"mkdtemp", a, p, c, "success">>
    /\ UNCHANGED collision

MkdtempFail(a) ==
    /\ actor[a].pc = "mkdtemp"
    /\ actor' = [actor EXCEPT ![a].pc = "using"]
    /\ last' = <<"mkdtemp", a, "error_return">>
    /\ UNCHANGED <<disk, collision>>

TryEX(a, k) ==
    /\ actor[a].pc = "try"
    /\ actor' = [actor EXCEPT ![a].target = k,
        ![a].ex = IF CanEX(k) THEN Locks[k] ELSE None,
        ![a].pc = IF CanEX(k) THEN "retire" ELSE "cleanup",
        ![a].pending = IF CanEX(k)
            THEN {e \in Entries : EntryKey(e) = k /\
                      (e = k \/ disk.root[e] # None)} ELSE {}]
    /\ last' = <<"lock_ex_try", a, k, CanEX(k)>>
    /\ UNCHANGED <<disk, collision>>

(***************************************************************************)
(* Each basename is attempted once per pass; failures skip this entry.    *)
(* This explicit diagnostic error policy is NOT a claimed Main ruling.    *)
(* No collision guard: the syscall attempts an occupied destination and   *)
(* records ENOTEMPTY. A missing parent is ENOENT, NOT a collision.         *)
(* Full nonempty trees suffice for the witness; empty-dir replacement and *)
(* arbitrary rename errors are outside this diagnostic's claim.           *)
(***************************************************************************)
Retire(a, e) ==
    /\ actor[a].pc = "retire" /\ e \in actor[a].pending
    /\ actor' = [actor EXCEPT ![a].pending = @ \ {e}]
    /\ LET c == disk.path[actor[a].ownPath] t == disk.root[e] IN
        IF c = None \/ t = None
        THEN /\ last' = <<"retire", a, e, "ENOENT">>
             /\ UNCHANGED <<disk, collision>>
        ELSE IF disk.child[c][e] # None
        THEN /\ collision' = TRUE
             /\ last' = <<"retire", a, e, c, "ENOTEMPTY">>
             /\ UNCHANGED disk
        ELSE /\ disk' = [disk EXCEPT !.root[e] = None, !.child[c][e] = t]
             /\ last' = <<"retire", a, e, c, t, "success">>
             /\ UNCHANGED collision

RetireDone(a) ==
    /\ actor[a].pc = "retire" /\ actor[a].pending = {}
    /\ actor' = [actor EXCEPT ![a].pc = "unlock"]
    /\ last' = <<"retire_done", a>>
    /\ UNCHANGED <<disk, collision>>

UnlockEX(a) ==
    /\ actor[a].pc = "unlock"
    /\ actor' = [actor EXCEPT ![a].pc = "cleanup", ![a].ex = None]
    /\ last' = <<"release_ex", a>>
    /\ UNCHANGED <<disk, collision>>

(***************************************************************************)
(* PROPOSED removal opens a trash path, then mutates the opened identity,  *)
(* one child phase at a time (RemoveContents:113-133). It may choose ANY   *)
(* trash path, including another actor's active container. Final rmdir is *)
(* path-based (RemoveTree:375), with actual success/ENOENT/ENOTEMPTY.       *)
(***************************************************************************)
OpenTrash(a, p) ==
    /\ actor[a].pc = "cleanup"
    /\ actor' = [actor EXCEPT ![a].removePath = p,
        ![a].removeContainer = disk.path[p],
        ![a].pc = IF disk.path[p] = None THEN "cleanup" ELSE "remove"]
    /\ last' = <<"remove_trash_open", a, p, disk.path[p]>>
    /\ UNCHANGED <<disk, collision>>

RemovePart(a, e) ==
    /\ actor[a].pc = "remove"
    /\ LET c == actor[a].removeContainer t == disk.child[c][e] IN
        /\ t # None
        /\ disk' = [disk EXCEPT
            !.body[t] = CASE @ = "empty" -> "gone"
                         [] @ = "partial" -> "empty"
                         [] OTHER -> "partial",
            !.child[c][e] = IF disk.body[t] = "empty" THEN None ELSE t]
        /\ last' = <<"remove_trash_child", a, c, e, t, disk'.body[t]>>
    /\ UNCHANGED <<actor, collision>>

RmdirTrash(a) ==
    /\ actor[a].pc = "remove"
    /\ LET p == actor[a].removePath c == disk.path[p] IN
        IF c = None
        THEN /\ last' = <<"remove_trash_rmdir", a, p, "ENOENT">>
             /\ UNCHANGED disk
        ELSE IF \A e \in Entries : disk.child[c][e] = None
        THEN /\ disk' = [disk EXCEPT !.path[p] = None]
             /\ last' = <<"remove_trash_rmdir", a, p, c, "success">>
        ELSE /\ last' = <<"remove_trash_rmdir", a, p, c, "ENOTEMPTY">>
             /\ UNCHANGED disk
    /\ actor' = [actor EXCEPT ![a].pc = "cleanup"]
    /\ UNCHANGED collision

EndSweep(a) ==
    /\ actor[a].pc = "cleanup"
    /\ actor' = [actor EXCEPT ![a].pc = "using"]
    /\ last' = <<"end_sweep", a>>
    /\ UNCHANGED <<disk, collision>>

Crash(a) ==
    /\ actor[a].pc # "dead"
    /\ actor' = [actor EXCEPT ![a].pc = "dead",
                   ![a].sh = None, ![a].ex = None]
    /\ last' = <<"crash", a>>
    /\ UNCHANGED <<disk, collision>>

Step(a) ==
    \/ (\E k \in Keys : LockSH(a, k) \/ TryEX(a, k))
    \/ Probe(a) \/ (\E t \in Trees : TmpMkdir(a, t))
    \/ Build(a, "place", "whole", "partial")
    \/ Build(a, "whole", "freeze", "whole")
    \/ Build(a, "freeze", "publish", "frozen") \/ Publish(a)
    \/ Build(a, "loser", "loser_empty", "partial")
    \/ Build(a, "loser_empty", "loser_final", "empty") \/ LoserFinal(a)
    \/ Use(a) \/ Release(a) \/ BeginSweep(a)
    \/ (\E p \in Paths, c \in Containers : Mkdtemp(a, p, c))
    \/ MkdtempFail(a) \/ (\E e \in Entries : Retire(a, e))
    \/ RetireDone(a) \/ UnlockEX(a) \/ (\E p \in Paths : OpenTrash(a, p))
    \/ (\E e \in Entries : RemovePart(a, e)) \/ RmdirTrash(a)
    \/ EndSweep(a) \/ Crash(a)
Next == \E a \in Actors : Step(a)

TypeOK ==
    /\ disk.root \in [Entries -> Trees \cup {None}]
    /\ disk.body \in [Trees -> Bodies]
    /\ disk.path \in [Paths -> Containers \cup {None}]
    /\ disk.child \in [Containers -> [Entries -> Trees \cup {None}]]
    /\ disk.usedTrees \subseteq Trees
    /\ disk.usedContainers \subseteq Containers
    /\ DOMAIN actor = Actors
    /\ \A a \in Actors :
        /\ actor[a].pc \in Pcs /\ actor[a].key \in Keys
        /\ actor[a].sh \in {None} \cup {Locks[k] : k \in Keys}
        /\ actor[a].ex \in {None} \cup {Locks[k] : k \in Keys}
        /\ actor[a].tree \in Trees \cup {None} /\ actor[a].opens \in Nat
        /\ actor[a].ownPath \in Paths /\ actor[a].removePath \in Paths
        /\ actor[a].ownContainer \in Containers \cup {None}
        /\ actor[a].removeContainer \in Containers \cup {None}
        /\ actor[a].target \in Keys /\ actor[a].pending \subseteq Entries
    /\ collision \in BOOLEAN

LocksExclude == \A a, b \in Actors : actor[a].ex # None =>
    actor[a].ex # actor[b].sh /\ (a # b => actor[a].ex # actor[b].ex)
PublishedWholeFrozen == \A k \in Keys :
    disk.root[k] # None => disk.body[disk.root[k]] = "frozen"
LaneNeverObservesPartial == \A a \in Actors :
    actor[a].pc \in {"using", "mkdtemp", "try", "retire", "unlock",
                       "cleanup", "remove"} =>
        /\ disk.root[actor[a].key] = actor[a].tree
        /\ disk.body[actor[a].tree] = "frozen"
RetirementDestinationAvailable == ~collision
=============================================================================
