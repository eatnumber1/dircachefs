\* SPDX-License-Identifier: MIT
---------------------------- MODULE readdir_handles ----------------------------
(***************************************************************************)
(* A directory handle's offsets across READDIR calls (F818; phase 22's two *)
(* handle kinds, docs/plan/phases/22-cancellation.md, items 1 and 6;       *)
(* docs/design.md, Population policy, "Offsets across calls"). dcfs.tla's  *)
(* readdir is one reply, so this module models the calls of one handle on  *)
(* one directory D, beside mutations of D's names and populations of D.    *)
(*                                                                         *)
(* A handle's offset space is fixed at its first call from offset 0, the   *)
(* only one here (no rewinddir). If that call finds D listable, before any *)
(* population of its own (a call here populates nothing), it is a cache    *)
(* handle: each later call replies the present row with the smallest rowid *)
(* past its offset, from the cache as it is then, and a population that    *)
(* records between two calls leaves the names a mutation is in flight on   *)
(* unknown (unknown rows are not replied). Else it is a stream handle:     *)
(* each later call replies the name with the smallest cookie past its      *)
(* offset, from the backing as it is then (getdents64 from the backing's   *)
(* own d_off). Neither holds a listing: the cache handle holds a rowid,    *)
(* the stream handle a cookie.                                             *)
(*                                                                         *)
(* Abstractions: a name is a number and its cookie is the name itself (the *)
(* backing's d_off order is a fixed total order); rowids come from a       *)
(* counter, so a row's rowid order is its insertion order; a reply carries *)
(* one entry; a population is one step (the merge's per-name guard, in     *)
(* dcfs_base.tla's ListingMayRecord, is checked by the MC_merge* cells;    *)
(* here it leaves every name a mutation is in flight on as it is); a       *)
(* mutation's syscall toggles its name (a create of an absent name, an     *)
(* unlink of a present one) and never fails; its phase 3 records the name  *)
(* or leaves it unknown (a phase 3 that failed); no rewinddir and no       *)
(* seekdir.                                                                *)
(*                                                                         *)
(* Checked: EachUnchangedOnce (across a handle's calls, a name no mutation *)
(* touched since the first call from offset 0 is replied at most once, and *)
(* at EOF exactly once if it was present, never if absent),                *)
(* HandleKeepsSpace (a handle never changes kind), CacheNeverWrong (the    *)
(* cache's known rows agree with the backing). The reach witness: a        *)
(* population records between two calls of a cache handle                  *)
(* (PopulateBetweenCacheCallsUnreached, expected violated). Bug            *)
(* "converts": each call picks its space anew (the cache's if D is         *)
(* listable then, else the backing's) and reads the handle's offset in it, *)
(* a cookie as a rowid or a rowid as a cookie: EachUnchangedOnce fails.    *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    N,          \* the names of D are 1..N, each its own cookie
    MaxMuts,    \* the mutations a behavior begins
    MaxOpens,   \* the handles a behavior opens, one after another
    Bug         \* "none" or "converts"

ASSUME N \in Nat \ {0}
ASSUME MaxMuts \in Nat /\ MaxOpens \in Nat
ASSUME Bug \in {"none", "converts"}

Names == 1..N

VARIABLES
    bk,         \* the names the backing directory holds
    row,        \* row[x]: "none" (no row), "present" or "unknown"
    rid,        \* rid[x]: x's rowid, 0 exactly while row[x] = "none"
    nextRow,    \* the next rowid the cache gives
    complete,   \* whether D's listing is marked complete
    mut,        \* mut[x]: "idle", "p1" (phase 1 done) or "sys" (syscall done)
    muts,       \* the mutations begun
    hk,         \* the handle's kind: "none" (no handle), "cache", "stream"
    pos,        \* its offset: the last rowid or cookie it replied, 0 at first
    eof,        \* whether its last call found nothing past the offset
    cnt,        \* cnt[x]: how often it replied x, at most 2
    chg,        \* chg[x]: a mutation of x was in flight at its offset-0
                \* call or began since
    atOpen,     \* atOpen[x]: x was in the backing at its offset-0 call
    opens       \* the handles opened

vars == <<bk, row, rid, nextRow, complete, mut, muts, hk, pos, eof, cnt,
          chg, atOpen, opens>>

\* D can be listed from the cache (cache::IsDirComplete): complete, and no
\* name unknown.
Listable == complete /\ \A x \in Names : row[x] # "unknown"

\* The rowids of a complete cache at Init: any order of the present names.
Orders(S) == {f \in [Names -> 0..N] :
                 /\ \A x \in Names : (f[x] = 0) = (x \notin S)
                 /\ \A x, y \in S : x # y => f[x] # f[y]}

Init ==
    /\ bk \in SUBSET Names
    /\ complete \in BOOLEAN
    /\ rid \in IF complete THEN Orders(bk) ELSE {[x \in Names |-> 0]}
    /\ row = [x \in Names |-> IF rid[x] = 0 THEN "none" ELSE "present"]
    /\ nextRow = N + 1
    /\ mut = [x \in Names |-> "idle"]
    /\ muts = 0
    /\ hk = "none" /\ pos = 0 /\ eof = FALSE
    /\ cnt = [x \in Names |-> 0]
    /\ chg = [x \in Names |-> FALSE]
    /\ atOpen = [x \in Names |-> FALSE]
    /\ opens = 0

UnchangedHandle == UNCHANGED <<hk, pos, eof, cnt, atOpen, opens>>

\* Phase 1 of a mutation of x: x unknown (a row inserted if it had none,
\* with the next rowid), the mutation in flight. An open handle sees x
\* changed.
Begin(x) ==
    /\ mut[x] = "idle" /\ muts < MaxMuts
    /\ mut' = [mut EXCEPT ![x] = "p1"]
    /\ muts' = muts + 1
    /\ row' = [row EXCEPT ![x] = "unknown"]
    /\ IF rid[x] = 0
       THEN /\ rid' = [rid EXCEPT ![x] = nextRow]
            /\ nextRow' = nextRow + 1
       ELSE UNCHANGED <<rid, nextRow>>
    /\ chg' = IF hk # "none" THEN [chg EXCEPT ![x] = TRUE] ELSE chg
    /\ UNCHANGED <<bk, complete>> /\ UnchangedHandle

\* The syscall: a create if x is absent, an unlink if present.
Sys(x) ==
    /\ mut[x] = "p1"
    /\ mut' = [mut EXCEPT ![x] = "sys"]
    /\ bk' = IF x \in bk THEN bk \ {x} ELSE bk \cup {x}
    /\ UNCHANGED <<row, rid, nextRow, complete, muts, chg>> /\ UnchangedHandle

\* Phase 3 and Mutation::End: x recorded as the syscall left it (an unlink
\* deletes the row), or left unknown (a phase 3 that failed).
End(x) ==
    /\ mut[x] = "sys"
    /\ mut' = [mut EXCEPT ![x] = "idle"]
    /\ \/ /\ x \in bk
          /\ row' = [row EXCEPT ![x] = "present"]
          /\ UNCHANGED rid
       \/ /\ x \notin bk
          /\ row' = [row EXCEPT ![x] = "none"]
          /\ rid' = [rid EXCEPT ![x] = 0]
       \/ UNCHANGED <<row, rid>>
    /\ UNCHANGED <<bk, nextRow, complete, muts, chg>> /\ UnchangedHandle

\* A population of D (another handle's listing, or a lookup's), when D is
\* not listable: every name no mutation is in flight on is recorded as the
\* backing holds it (a row it has keeps its rowid; new rows take the next
\* rowids in the listing's order), every other is left as it is, and D is
\* marked complete.
Populate ==
    /\ ~Listable
    /\ LET idle == {x \in Names : mut[x] = "idle"}
           new == {x \in idle \cap bk : rid[x] = 0}
           Rank(x) == Cardinality({y \in new : y < x})
       IN /\ row' = [x \in Names |->
                       IF x \notin idle THEN row[x]
                       ELSE IF x \in bk THEN "present" ELSE "none"]
          /\ rid' = [x \in Names |->
                       IF x \notin idle THEN rid[x]
                       ELSE IF x \notin bk THEN 0
                       ELSE IF x \in new THEN nextRow + Rank(x)
                       ELSE rid[x]]
          /\ nextRow' = nextRow + Cardinality(new)
    /\ complete' = TRUE
    /\ UNCHANGED <<bk, mut, muts, chg>> /\ UnchangedHandle

\* The first call from offset 0 (opendir, then the first READDIR): the
\* handle's kind is fixed now, by whether D is listable. Its reply is a
\* Call.
Open ==
    /\ hk = "none" /\ opens < MaxOpens
    /\ hk' = IF Listable THEN "cache" ELSE "stream"
    /\ pos' = 0 /\ eof' = FALSE
    /\ cnt' = [x \in Names |-> 0]
    /\ chg' = [x \in Names |-> mut[x] # "idle"]
    /\ atOpen' = [x \in Names |-> x \in bk]
    /\ opens' = opens + 1
    /\ UNCHANGED <<bk, row, rid, nextRow, complete, mut, muts>>

\* The space a call reads: the handle's kind; under Bug "converts", the
\* cache's if D is listable now, else the backing's.
Space == IF Bug = "converts"
         THEN IF Listable THEN "cache" ELSE "stream"
         ELSE hk

\* What a call in space s may reply, and each candidate's offset: present
\* rows past the offset in rowid order, or the backing's names past it in
\* cookie order.
Cands(s) == IF s = "cache"
            THEN {x \in Names : row[x] = "present" /\ rid[x] > pos}
            ELSE {x \in bk : x > pos}
Key(s, x) == IF s = "cache" THEN rid[x] ELSE x

\* A READDIR from the handle's offset: the next entry, or EOF.
Call ==
    /\ hk # "none" /\ ~eof
    /\ hk' = Space
    /\ LET s == Space
           C == Cands(s)
       IN IF C = {}
          THEN /\ eof' = TRUE
               /\ UNCHANGED <<pos, cnt>>
          ELSE LET x == CHOOSE y \in C :
                            \A z \in C : Key(s, y) <= Key(s, z)
               IN /\ pos' = Key(s, x)
                  /\ cnt' = [cnt EXCEPT ![x] = IF @ < 2 THEN @ + 1 ELSE 2]
                  /\ UNCHANGED eof
    /\ UNCHANGED <<bk, row, rid, nextRow, complete, mut, muts, chg, atOpen,
                   opens>>

\* Releasedir after EOF.
Release ==
    /\ hk # "none" /\ eof
    /\ hk' = "none"
    /\ UNCHANGED <<bk, row, rid, nextRow, complete, mut, muts, pos, eof, cnt,
                   chg, atOpen, opens>>

Next ==
    \/ \E x \in Names : Begin(x) \/ Sys(x) \/ End(x)
    \/ Populate \/ Open \/ Call \/ Release

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ bk \subseteq Names
    /\ row \in [Names -> {"none", "present", "unknown"}]
    /\ rid \in [Names -> Nat] /\ nextRow \in Nat
    /\ \A x \in Names : (rid[x] = 0) = (row[x] = "none")
    /\ complete \in BOOLEAN
    /\ mut \in [Names -> {"idle", "p1", "sys"}] /\ muts \in 0..MaxMuts
    /\ hk \in {"none", "cache", "stream"} /\ pos \in Nat /\ eof \in BOOLEAN
    /\ cnt \in [Names -> 0..2]
    /\ chg \in [Names -> BOOLEAN] /\ atOpen \in [Names -> BOOLEAN]
    /\ opens \in 0..MaxOpens

\* The cache's known rows agree with the backing: a present row's name is
\* in it, and in a complete listing a name with no row is not.
CacheNeverWrong ==
    \A x \in Names :
        /\ row[x] = "present" => x \in bk
        /\ (complete /\ row[x] = "none") => x \notin bk

\* Across an open handle's calls, a name no mutation touched since its
\* offset-0 call is replied at most once, and by EOF exactly once if the
\* backing held it then (and so throughout), never if not.
EachUnchangedOnce ==
    hk # "none" =>
        \A x \in Names : ~chg[x] =>
            /\ cnt[x] <= 1
            /\ eof => cnt[x] = IF atOpen[x] THEN 1 ELSE 0

\* A handle keeps the kind its offset-0 call gave it until it is released.
HandleKeepsSpace == [][hk # "none" /\ hk' # "none" => hk' = hk]_vars

\* The reach witness: a population that changes the cache between two
\* calls of a cache handle (expected violated, so that EachUnchangedOnce is
\* checked across one).
PopulateBetweenCacheCallsUnreached ==
    [][~(hk = "cache" /\ pos > 0 /\ ~eof /\ Populate /\ row' # row)]_vars
=============================================================================
