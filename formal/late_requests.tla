\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE late_requests ---------------------------
(***************************************************************************)
(* What dcfs records and lets the kernel keep over an NFS source after a   *)
(* run was killed in a change (row F3155). README.md, "The late requests   *)
(* model".                                                                 *)
(*                                                                         *)
(* A signal ends the wait of a system call on an NFS mount, not its        *)
(* request: the server may do that at any time after, also once the next   *)
(* run has read what it changes. No request of that run's brings the       *)
(* change, so nothing it has recorded is made unknown for it.              *)
(*                                                                         *)
(* The rules:                                                              *)
(*  1. A change marks its objects dirty and makes them unknown before its  *)
(*     request. One is made at a time, and what it did is recorded after   *)
(*     the answer. A change of dcfs's own (a time put back) is one too.    *)
(*  2. A start after a kill in the same boot notes the dirty objects that  *)
(*     are unknown, before it makes every dirty one unknown.               *)
(*  3. Nothing is recorded of a noted object, and the kernel keeps nothing *)
(*     of it: each use asks the client. This run's own changes of it are   *)
(*     no exception.                                                       *)
(*  4. An object without a row that is found in a noted directory is noted *)
(*     then: a create may have made it, whose attributes the client sets   *)
(*     with a second request (fs/nfs/nfs4proc.c:_nfs4_do_open, Linux       *)
(*     v6.18), and dcfs learns of the object only from the answer. So is   *)
(*     one that this run makes, links or moves there: the old request goes *)
(*     by the names, whatever has them once it is done.                    *)
(*  5. The notes are in the cache's database, and stay when a start makes  *)
(*     an empty cache by itself, which first does what rule 2 says. (Who   *)
(*     deletes the cache deletes them too: CacheDeleted.)                  *)
(*  6. They end with the boot. The server gives the machine no session     *)
(*     until the requests of its earlier boot are done, and does none of   *)
(*     them after (NfsFactsTest.ABootedClientWaitsForTheOldOnesCalls).     *)
(*                                                                         *)
(* Abstractions: a directory "d", a file "f" and one, "new", that a create *)
(* makes. A request goes by names: "new" is also the name that the create  *)
(* uses, and "f" may be moved onto it, once. That stands for a link of "f" *)
(* there too: both give the name to an object that has a row. A number     *)
(* stands for all there is to know of an object; it goes up with each      *)
(* change. What the client itself caches is left out: it is checked by the *)
(* server's change attribute, and a program on the NFS mount is told the   *)
(* same. Nobody but dcfs changes the export.                               *)
(*                                                                         *)
(* Nothing is read while a change is under way (Use needs Idle), since dcfs*)
(* serves on one thread. With more, a listing could record a file whose    *)
(* create has its second request yet to come. After a kill that row would  *)
(* be there and valid, so rule 2 would pass over the file, and rule 4 notes*)
(* only what has no row.                                                   *)
(*                                                                         *)
(* With more threads two things keep such reads out of the cache. Of "d"   *)
(* and "f" a GETATTR, or a LOOKUP of a name that the kernel has, comes     *)
(* without the directory's lock: dcfs refuses to record it, as the change  *)
(* named them before its request (CanFill, FillGuards::inflight). It cannot*)
(* have named "new", whose id it does not know yet. That rests on the      *)
(* kernel: an open that creates has the directory's lock for itself until  *)
(* dcfs answers (fs/namei.c:open_last_lookups, from v7.3 lookup_open), and *)
(* a first lookup of a name (lookup_slow) and a listing                    *)
(* (fs/readdir.c:iterate_dir) share it, so dcfs gets neither meanwhile     *)
(* (PassthroughRightsFactsTest.ACreateKeepsLookupAndListingAway). A read of*)
(* dcfs's own that finds names in a directory would not have that lock.    *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS
    MaxChanges,   \* bound on changes
    MaxStarts,    \* bound on starts
    ServerWaits,  \* rule 6 holds of the server
    CacheDeleted, \* somebody deletes the cache, after a kill too: what is
                  \* noted goes with it, and what would be
    Bugs          \* the rules left out, by name: known_bugs/late_requests_*

\* Rule 1: dcfs's own changes make no mark.
BugUnmarked == "unmarked" \in Bugs
\* Rule 2: nothing is noted.
BugNotNoted == "not_noted" \in Bugs
\* Rule 3: a read is recorded all the same, or what a change did, or the
\* kernel keeps it.
BugReadRecorded == "read_recorded" \in Bugs
BugChangeRecorded == "change_recorded" \in Bugs
BugKernelKeeps == "kernel_keeps" \in Bugs
\* Rule 4: what is found there is recorded, or what this run makes there.
BugFoundRecorded == "found_recorded" \in Bugs
BugPutRecorded == "put_recorded" \in Bugs
\* Or what it moves there.
BugMovedRecorded == "moved_recorded" \in Bugs
\* Rule 5: the notes go when a start makes an empty cache.
BugNotesInCache == "notes_in_cache" \in Bugs
\* Or the marks go with the rows, before rule 2.
BugMarksDropped == "marks_dropped" \in Bugs
\* Rule 6: they last for one run.
BugOneRun == "one_run" \in Bugs

Objects == {"d", "f", "new"}
\* In a request: it gives "f" the name "new".
Onto == "onto"
None == 0        \* at the server: there is no such object
Unknown == 100   \* in the cache: nothing is recorded

VARIABLES
    server,   \* what the server has of each object
    moved,    \* whether the name "new" leads to "f" there
    late,     \* the requests of killed runs that it has yet to do: their
              \* objects, and the number of the change
    row,      \* what the cache has of each: a value, Unknown, or None, no row
    dirty,    \* the objects marked
    noted,    \* the objects of rule 2, and of rule 4: "changed" and "found"
    kernel,   \* what the kernel keeps of each, or Unknown
    op,       \* the change under way: the requests it has yet to be told the
              \* end of, the first of which is at the server; and its objects
    run,      \* "up", "stopped" or "killed"
    changes, starts

vars == <<server, moved, late, row, dirty, noted, kernel, op, run, changes,
          starts>>

NoOp == [requests |-> <<>>, objects |-> {}, done |-> FALSE]

TypeOK ==
    /\ server \in [Objects -> 0..(2 * MaxChanges + 1)]
    /\ moved \in BOOLEAN
    /\ late \subseteq [of : SUBSET (Objects \cup {Onto}), by : 1..MaxChanges]
    /\ row \in [Objects -> 0..(2 * MaxChanges + 1) \cup {Unknown}]
    /\ kernel \in [Objects -> 1..(2 * MaxChanges + 1) \cup {Unknown}]
    /\ dirty \subseteq Objects
    /\ noted \in [{"changed", "found"} -> SUBSET Objects]
    /\ op \in [requests : Seq(SUBSET (Objects \cup {Onto})),
               objects : SUBSET Objects, done : BOOLEAN]
    /\ run \in {"up", "stopped", "killed"}
    /\ changes \in 0..MaxChanges /\ starts \in 1..MaxStarts

Init ==
    /\ server = [o \in Objects |-> IF o = "new" THEN None ELSE 1]
    /\ moved = FALSE
    /\ late = {}
    /\ row = [o \in Objects |-> None]
    /\ dirty = {}
    /\ noted = [k \in {"changed", "found"} |-> {}]
    /\ kernel = [o \in Objects |-> Unknown]
    /\ op = NoOp
    /\ run = "up" /\ changes = 0 /\ starts = 1

Noted == noted["changed"] \cup noted["found"]
Idle == run = "up" /\ op = NoOp

\* The objects that the request `r` changes now. It finds under the name "new"
\* what that leads to; the create's second request has the handle of the object
\* "new", if there is one. A move onto the name takes it from that object.
Hits(r) ==
    (r \cap {"d", "f"})
    \cup (IF "new" \in r /\ moved THEN {"f"} ELSE {})
    \cup (IF \/ "new" \in r /\ (~moved \/ server["new"] # None)
             \/ Onto \in r /\ server["new"] # None
          THEN {"new"} ELSE {})

\* The server does the request `r`.
Do(r) ==
    /\ server' = [o \in Objects |-> IF o \in Hits(r) THEN server[o] + 1
                                    ELSE server[o]]
    /\ moved' = (moved \/ Onto \in r)

-----------------------------------------------------------------------------
(* A change.                                                               *)

\* Of the objects `put`, which get names in the directory: those to be noted.
PutThere(put) == IF "d" \in noted["changed"] THEN put ELSE {}

\* Phase 1, and the first request goes out.
Begin(requests, objects, put, marks) ==
    /\ Idle /\ changes < MaxChanges /\ changes' = changes + 1
    /\ op' = [requests |-> requests, objects |-> objects, done |-> FALSE]
    /\ dirty' = IF marks THEN dirty \cup {o \in objects : row[o] # None}
                ELSE dirty
    /\ row' = [o \in Objects |-> IF o \in objects /\ row[o] # None THEN Unknown
                                 ELSE row[o]]
    /\ kernel' = [o \in Objects |-> IF o \in objects THEN Unknown
                                    ELSE kernel[o]]
    /\ noted' = [noted EXCEPT !["found"] = @ \cup PutThere(put)]
    /\ UNCHANGED <<server, moved, late, run, starts>>

\* A name is known before it is changed, and so has a row.
Moved == IF BugMovedRecorded THEN {} ELSE {"f"}
Rename == row["d"] # None /\ row["f"] # None
          /\ Begin(<<{"d", "f"}>>, {"d", "f"}, Moved, TRUE)
MoveOnto == row["d"] # None /\ row["f"] # None
            /\ server["new"] = None /\ ~moved
            /\ Begin(<<{"d", "f", Onto}>>, {"d", "f"}, Moved, TRUE)
Create == row["d"] # None /\ server["new"] = None /\ ~moved
          /\ Begin(<<{"d", "new"}, {"new"}>>, {"d", "new"}, {}, TRUE)
PutTimeBack == row["d"] # None /\ Begin(<<{"d"}>>, {"d"}, {}, ~BugUnmarked)

ServerDoes ==
    /\ op # NoOp /\ ~op.done
    /\ Do(Head(op.requests)) /\ op' = [op EXCEPT !.done = TRUE]
    /\ UNCHANGED <<late, row, dirty, noted, kernel, run, changes, starts>>

NextRequest ==
    /\ op.done /\ Len(op.requests) > 1
    /\ op' = [op EXCEPT !.requests = Tail(@), !.done = FALSE]
    /\ UNCHANGED <<server, moved, late, row, dirty, noted, kernel, run,
                   changes, starts>>

\* Phase 3. It may fail, or be cut: the objects stay unknown.
\* What a create has made has its handle only now.
Made == IF BugPutRecorded THEN {} ELSE {"new"}
Recorded(o) == (o \notin Noted \cup PutThere(Made) \/ BugChangeRecorded)
End ==
    /\ op.done /\ Len(op.requests) = 1 /\ op' = NoOp
    /\ noted' = [noted EXCEPT !["found"] =
                   @ \cup PutThere(op.objects \cap Made)]
    /\ \E records \in BOOLEAN :
         row' = [o \in Objects |->
                   IF o \notin op.objects THEN row[o]
                   ELSE IF records /\ Recorded(o) THEN server[o] ELSE Unknown]
    /\ dirty' = dirty \cup op.objects
    /\ UNCHANGED <<server, moved, late, kernel, run, changes, starts>>

-----------------------------------------------------------------------------
(* The rest of a run.                                                      *)

\* A program uses `o`. An object is found in the directory.
Use(o) ==
    /\ Idle /\ server[o] # None
    /\ LET found == row[o] = None /\ "d" \in noted["changed"]
                    /\ o # "d" /\ ~BugFoundRecorded
           asks == o \in Noted \/ found
       IN /\ noted' = [noted EXCEPT !["found"] = @ \cup
                         (IF found THEN {o} ELSE {})]
          /\ row' = [row EXCEPT ![o] =
                       IF asks /\ ~BugReadRecorded THEN Unknown
                       ELSE IF @ \in {None, Unknown} THEN server[o] ELSE @]
          /\ kernel' = [kernel EXCEPT ![o] =
                          IF asks /\ ~BugKernelKeeps THEN Unknown
                          ELSE IF row'[o] = Unknown THEN server[o]
                          ELSE row'[o]]
    /\ UNCHANGED <<server, moved, late, dirty, op, run, changes, starts>>

\* A sync point takes the mark off what is durable.
SyncPoint ==
    /\ Idle /\ \E o \in dirty : dirty' = dirty \ {o}
    /\ UNCHANGED <<server, moved, late, row, noted, kernel, op, run, changes,
                   starts>>

LateRequest ==
    \E r \in late :
        /\ Do(r.of) /\ late' = late \ {r}
        /\ UNCHANGED <<row, dirty, noted, kernel, op, run, changes, starts>>

-----------------------------------------------------------------------------
(* Stops and starts.                                                       *)

Stop ==
    /\ Idle /\ run' = "stopped"
    /\ kernel' = [o \in Objects |-> Unknown]
    /\ UNCHANGED <<server, moved, late, row, dirty, noted, op, changes,
                   starts>>

\* The request at the server is no longer waited for, and the next is not sent.
Kill ==
    /\ run = "up" /\ run' = "killed" /\ op' = NoOp
    /\ late' = IF op = NoOp \/ op.done THEN late
               ELSE late \cup {[of |-> Head(op.requests), by |-> changes]}
    /\ kernel' = [o \in Objects |-> Unknown]
    /\ UNCHANGED <<server, moved, row, dirty, noted, changes, starts>>

\* `empty`: the cache is as it was ("no"), or an empty one, which the start
\* makes in the place of it ("start") or which has none before it ("deleted").
Start(boot, empty) ==
    /\ run # "up" /\ starts < MaxStarts /\ starts' = starts + 1
    /\ (boot /\ ServerWaits) => late = {}
    /\ empty = "deleted" => CacheDeleted
    /\ LET before == IF \/ boot \/ BugOneRun \/ empty = "deleted"
                        \/ empty = "start" /\ BugNotesInCache
                     THEN [k \in {"changed", "found"} |-> {}] ELSE noted
           changed == IF \/ run # "killed" \/ boot \/ empty = "deleted"
                         \/ empty = "start" /\ BugMarksDropped
                         \/ BugNotNoted
                      THEN {}
                      ELSE {o \in dirty : row[o] = Unknown}
       IN noted' = [before EXCEPT !["changed"] = @ \cup changed]
    /\ row' = [o \in Objects |->
                 IF empty # "no" THEN None
                 ELSE IF run = "killed" /\ o \in dirty THEN Unknown
                 ELSE row[o]]
    /\ dirty' = IF empty # "no" THEN {} ELSE dirty
    /\ run' = "up"
    /\ UNCHANGED <<server, moved, late, kernel, op, changes>>

Next ==
    \/ Rename \/ MoveOnto \/ Create \/ PutTimeBack
    \/ ServerDoes \/ NextRequest \/ End
    \/ (\E o \in Objects : Use(o)) \/ SyncPoint \/ LateRequest
    \/ Stop \/ Kill
    \/ \E boot \in BOOLEAN, empty \in {"no", "start", "deleted"} :
        Start(boot, empty)

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
\* dcfs serves from its cache, and the kernel from its own, only what the
\* server has.
RowsTrue ==
    run = "up" => \A o \in Objects : row[o] \in {None, Unknown, server[o]}
KernelTrue == \A o \in Objects : kernel[o] \in {Unknown, server[o]}
=============================================================================
