\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE gone_rows -----------------------------
(***************************************************************************)
(* The recorded link count of a file (row F3078): a removal and a start    *)
(* delete rows by it, so it must never be below the file's links, and with *)
(* it the row of a removed file goes though the file could not be read.    *)
(* README.md, "The gone rows model".                                       *)
(*                                                                         *)
(* A removal's phase 3 deletes the row of a file with no link left. It may *)
(* be unable to read the file, and its delete may be refused. Three rules: *)
(*  1. A LINK raises the count in its phase 1, before the link is there.   *)
(*     Only what reads the file lowers it again, whatever of the LINK      *)
(*     fails.                                                              *)
(*  2. A removal that cannot read the file takes one off the count, and at *)
(*     0 the row goes.                                                     *)
(*  3. A refused delete is tried again at the next removal and at the stop.*)
(*                                                                         *)
(* A row can still outlive its file. fsck.dcfs --with-source (row F3220),  *)
(* which runs while dcfs does not, deletes it by what it has seen (Check): *)
(*  4. It has read all of SOURCE, with no error, and no name led to f.     *)
(*  5. SOURCE is a whole file system, so that no link of f can be outside. *)
(*  6. f's handle, opened after the walk, says ESTALE.                     *)
(*  7. The backing is synced before the delete.                            *)
(* Another object with f's number does for 4 to 6, and 7 is needed too.    *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - One file f, and two directories with a place for one name each: a    *)
(*    place stands for its directory. Requests are served one at a time; a *)
(*    mutation is its phase 1 and syscall, then phase 3.                   *)
(*  - A power loss leaves the backing in any state since the last sync     *)
(*    point, and the database in any since its last durable commit,        *)
(*    separately.                                                          *)
(*  - A recovering start's probe of a dirty row by its handle finds the    *)
(*    file, or ESTALE, which decides nothing: no row goes by it.           *)
(*  - A rename keeps the count, and one over f is a removal of it.         *)
(*  - f may have a link outside SOURCE, which nothing here removes.        *)
(*  - What the check cannot read is f: then its name is an error of the    *)
(*    walk, and its handle says ESTALE, as a removed file's does. The walk *)
(*    may miss a name that another program moves meanwhile; not in the     *)
(*    model is that one of a file which the disk cannot read either: then  *)
(*    the row would go. Nothing may change the backing behind dcfs         *)
(*    (docs/design.md, Assumptions), and the manual says so of the check.  *)
(*  - The rows an orderly stop leaves carried are recovered here by a      *)
(*    later crash with the others: a superset of what the code recovers.   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    MaxMuts,       \* bound on mutations
    Crashes,       \* the daemon may crash, or a stop's delete be refused
    PowerLosses,   \* a power loss may come
    Bugs           \* the bugs put back, by name: known_bugs/gone_rows_* each
                   \* puts back the one it is named after

\* Rule 1, 2 or 3 left out.
BugLinkNotCounted == "link_not_counted" \in Bugs
BugNoCountOff == "no_count_off" \in Bugs
BugNoRetry == "no_retry" \in Bugs
\* A count of 0 deletes the row on another boot too, as before F3078.
BugCountOutlivesBoot == "count_outlives_boot" \in Bugs
\* Rule 4, 5, 6 or 7 left out: the walk's errors passed over; a recorded count
\* of at most 1 taken for no link outside; the walk alone believed; no sync.
BugCheckPassesErrors == "check_passes_errors" \in Bugs
BugCheckTrustsCount == "check_trusts_count" \in Bugs
BugCheckAsksNoHandle == "check_asks_no_handle" \in Bugs
BugCheckNoSync == "check_no_sync" \in Bugs

Places == {"a", "b"}

VARIABLES
    outside, \* f has a link outside SOURCE too
    checked, \* the check has deleted a row (history)
    holds,   \* the places that hold f, on the backing
    held,    \* the backing state that the next power loss leaves, chosen at
             \* each change
    db,      \* the database
    dbs,     \* the same of the database
    durable, \* the dirty marks that are durable (dirty.durable)
    pend,    \* the mutation between its syscall and its phase 3
    retry,   \* the delete of f's row was refused (in memory)
    linkable, \* f is an O_TMPFILE file held open that no link has named yet
    run,     \* "up" or "down"
    clean,   \* the last run stopped in order, and no power loss came since
    wrong,   \* a live file's row went by its count (history)
    muts     \* mutations so far

vars == <<outside, checked, holds, held, db, dbs, durable, pend, retry, linkable, run, clean,
          wrong, muts>>

(* The database:                                                           *)
(*   row    f has a row                                                    *)
(*   cnt    its recorded link count                                        *)
(*   dent   each place's name: "unknown", "absent" or "f"                  *)
(*   dirty  the dirty set: "f", and a place for its directory              *)
(*   above  (checking only) the count may be above the links: a LINK that  *)
(*          did not happen, a removal of another link that was not         *)
(*          recorded, or what a power loss undid, and no read since        *)

Live(h) == h # {} \/ outside
Links(h) == Cardinality(h) + (IF outside THEN 1 ELSE 0)
Named(d) == \E p \in Places : d.dent[p] = "f"

\* What a power loss may leave once `new` is there and not durable: that, or
\* what it left before. So each state since the last durable one is some
\* behaviour's.
Either(new, before) == IF PowerLosses THEN {new, before} ELSE {new}

\* A commit: durable or not.
Commit(d, sync) ==
    /\ db' = d
    /\ dbs' \in IF sync THEN {d} ELSE Either(d, dbs)
\* The backing changed.
Change(h) ==
    /\ holds' = h
    /\ held' \in Either(h, held)

\* f read: its count is what it is.
Read(d) == [d EXCEPT !.cnt = Links(holds), !.above = FALSE]
\* The row deleted: its names unknown (inodes_delete_unknowns).
Without(d) ==
    [d EXCEPT !.row = FALSE, !.cnt = 0, !.above = FALSE,
              !.dirty = @ \ {"f"},
              !.dent = [p \in Places |-> IF @[p] = "f" THEN "unknown" ELSE @[p]]]
\* The row deleted by its count: wrong of a live file.
Judge(gone) == wrong' = (wrong \/ (gone /\ Live(holds)))

\* What only the check changes, and what nothing does.
Rest == UNCHANGED <<outside, checked>>

Up == run = "up" /\ pend = <<>>

Init ==
    /\ outside \in BOOLEAN /\ checked = FALSE
    /\ holds \in SUBSET Places
    /\ held = holds
    /\ db = [row |-> FALSE, cnt |-> 0, dent |-> [p \in Places |-> "unknown"],
             dirty |-> {}, above |-> FALSE]
    /\ dbs = db
    /\ durable = {}
    /\ pend = <<>>
    /\ retry = FALSE /\ linkable = FALSE
    /\ run = "up" /\ clean = FALSE
    /\ wrong = FALSE
    /\ muts = 0

-----------------------------------------------------------------------------
(* Requests.                                                               *)

\* A look-up of an unknown name reads what it finds.
Resolve(p) ==
    /\ Rest
    /\ Up /\ db.dent[p] = "unknown"
    /\ Commit(IF p \in holds
              THEN [Read(db) EXCEPT !.row = TRUE, !.dent[p] = "f"]
              ELSE [db EXCEPT !.dent[p] = "absent"], FALSE)
    /\ UNCHANGED <<holds, held, durable, pend, retry, linkable, run, clean,
                   wrong, muts>>

\* A mutation's phase 1, durable unless its marks are already, and its syscall,
\* which happens (h), or fails or is interrupted: phase 1's records stay.
Mutation(m, d, marks, h) ==
    /\ Rest
    /\ Up /\ muts < MaxMuts /\ muts' = muts + 1
    /\ durable' = durable \cup marks
    /\ LET marked == [d EXCEPT !.dirty = @ \cup marks]
           sync == ~(marks \subseteq durable)
       IN \/ /\ pend' = m /\ Change(h) /\ Commit(marked, sync)
          \/ /\ pend' = <<>> /\ UNCHANGED <<holds, held>>
             /\ Commit([marked EXCEPT !.above = @ \/ m[1] = "link"], sync)
    /\ UNCHANGED <<run, clean, wrong>>

\* TMPFILE: f made, with no name; its row says 0 links and is dirty.
Tmpfile ==
    /\ Rest
    /\ Up /\ ~linkable /\ ~db.row /\ ~dbs.row /\ ~Live(holds) /\ ~Live(held)
    /\ \A p \in Places : db.dent[p] # "f"
    /\ Commit([db EXCEPT !.row = TRUE, !.cnt = 0, !.above = FALSE,
                         !.dirty = @ \cup {"f"}], FALSE)
    /\ linkable' = TRUE
    /\ durable' = durable \ {"f"}
    /\ UNCHANGED <<holds, held, pend, retry, run, clean, wrong, muts>>

\* LINK of f to place p. Only a file with a name can be linked, or an O_TMPFILE
\* file until its first link. (Rule 1.)
Link(p) ==
    /\ Live(holds) \/ linkable
    /\ db.row /\ p \notin holds /\ db.dent[p] # "f"
    /\ Mutation(<<"link", p>>,
                [db EXCEPT !.dent[p] = "unknown",
                           !.cnt = IF BugLinkNotCounted THEN @ ELSE @ + 1],
                {"f", p}, holds \cup {p})
    /\ linkable' = (linkable /\ ~Live(holds'))
    /\ UNCHANGED retry

\* UNLINK of place p, whose name is known (it is resolved first).
Remove(p) ==
    /\ p \in holds /\ db.dent[p] = "f"
    /\ Mutation(<<"remove", p>>, [db EXCEPT !.dent[p] = "unknown"],
                {"f", p}, holds \ {p})
    /\ UNCHANGED <<retry, linkable>>

\* A delete of the row if `gone`, which the database may refuse: it is kept in
\* mind (rule 3).
Settled(d, gone) ==
    \/ /\ Commit(IF gone THEN Without(d) ELSE d, FALSE)
       /\ retry' = (retry /\ ~gone)
       /\ Judge(gone)
    \/ /\ gone
       /\ Commit(d, FALSE)
       /\ retry' = ~BugNoRetry
       /\ UNCHANGED wrong

Kind == pend[1]
At == pend[2]
\* Phase 3 with the file read.
Phase3Read ==
    LET d == [Read(db) EXCEPT !.dent[At] = IF Kind = "link" THEN "f"
                                          ELSE "absent"]
    IN Settled(d, ~Live(holds) \/ (retry /\ Kind = "remove"))
\* ... with the file not read (EMFILE, an I/O error, a bare ESTALE): a LINK
\* records nothing, a removal takes one off (rule 2).
Phase3Unread ==
    IF Kind = "link"
    THEN UNCHANGED <<db, dbs, retry, wrong>>
    ELSE LET off == ~BugNoCountOff
             last == off /\ db.cnt <= 1
             d == [db EXCEPT !.dent[At] = "absent",
                             !.cnt = IF off /\ @ > 0 THEN @ - 1 ELSE @]
         IN Settled(d, last \/ retry)
\* ... whose transaction failed whole.
Phase3Failed ==
    /\ retry' = (retry \/ (Kind = "remove" /\ ~Live(holds) /\ ~BugNoRetry))
    /\ Commit([db EXCEPT !.above = @ \/ (Kind = "remove" /\ Live(holds))],
              FALSE)
    /\ UNCHANGED wrong
Phase3 ==
    /\ Rest
    /\ run = "up" /\ pend # <<>>
    /\ Phase3Read \/ Phase3Unread \/ Phase3Failed
    /\ pend' = <<>>
    /\ UNCHANGED <<holds, held, durable, linkable, run, clean, muts>>

\* A sync point, which may leave dirty rows though all is durable: ones not old
\* enough, or that wait for a proof.
Sync ==
    /\ Rest
    /\ Up /\ db.dirty # {}
    /\ held' = holds
    /\ \E left \in SUBSET db.dirty \ {db.dirty} :
         /\ Commit([db EXCEPT !.dirty = left], FALSE)
         /\ durable' = durable \cap left
    /\ UNCHANGED <<holds, pend, retry, linkable, run, clean, wrong, muts>>

-----------------------------------------------------------------------------
(* The stop, a crash and the start.                                        *)

Down ==
    /\ run' = "down" /\ pend' = <<>> /\ retry' = FALSE /\ durable' = {}
    /\ linkable' = FALSE

\* An orderly stop, whose checkpoint makes the database durable. It deletes the
\* row whose delete was refused, and that of an O_TMPFILE file no link named, by
\* its last release.
AtStop == db.row /\ (retry \/ linkable)
StopWith(gone) ==
    /\ Rest
    /\ Up
    /\ Commit(IF gone THEN Without(db) ELSE db, TRUE)
    /\ Judge(gone)
    /\ clean' = TRUE
    /\ Down
    /\ UNCHANGED <<holds, held, muts>>
\* (A stop whose delete is refused leaves the row as a crash would: not where
\* there are no crashes.)
Stop == StopWith(AtStop) \/ (Crashes /\ StopWith(FALSE))

Crash ==
    /\ Rest
    /\ Crashes /\ run # "down" /\ clean' = FALSE
    /\ Down
    /\ UNCHANGED <<holds, held, db, dbs, wrong, muts>>

\* The next start is on another boot, and takes no recorded 0 for true: the
\* power loss may have undone the removal (DoubtUnlinkedRows, taken here).
PowerLoss ==
    /\ Rest
    /\ PowerLosses /\ clean' = FALSE
    /\ Commit([dbs EXCEPT !.above = TRUE,
                          !.cnt = IF @ = 0 /\ ~BugCountOutlivesBoot
                                  THEN 1 ELSE @], TRUE)
    /\ holds' = held /\ held' = held
    /\ Down
    /\ UNCHANGED <<wrong, muts>>

\* The start's sweep: a row with no link and no name goes (ForgetUnnamedRows).
Swept(d) == d.row /\ d.cnt = 0 /\ ~Named(d)

\* The start after an orderly stop on the same boot forgets nothing else.
StartTrusting ==
    /\ Rest
    /\ run = "down" /\ clean
    /\ Commit(IF Swept(db) THEN Without(db) ELSE db, TRUE)
    /\ Judge(Swept(db))
    /\ run' = "up" /\ clean' = FALSE
    /\ UNCHANGED <<holds, held, durable, pend, retry, linkable, muts>>

\* Any other start: a dirty directory's names are forgotten, and a dirty file's
\* (RecoverDirty); then the sweep.
StartRecovering ==
    /\ Rest
    /\ run = "down" /\ ~clean
    /\ LET r == [db EXCEPT !.dent = [p \in Places |->
                   IF p \in db.dirty \/ ("f" \in db.dirty /\ @[p] = "f")
                   THEN "unknown" ELSE @[p]]]
       IN /\ Judge(Swept(r))
          /\ Commit(IF Swept(r) THEN Without(r) ELSE r, TRUE)
    /\ run' = "up"
    /\ UNCHANGED <<holds, held, durable, pend, retry, linkable, clean, muts>>

\* fsck.dcfs --with-source -y (rules 4 to 7), which holds the instance lock.
\* `reads`: the disk can read f now.
Check ==
    /\ run = "down" /\ db.row
    /\ \E reads \in BOOLEAN :
         LET walked == holds = {} \/ reads \/ BugCheckPassesErrors
             whole == IF BugCheckTrustsCount THEN db.cnt <= 1 ELSE ~outside
             estale == ~reads \/ ~Live(holds) \/ BugCheckAsksNoHandle
         IN ~Live(holds) \/ (walked /\ whole /\ estale)
    /\ held' = IF BugCheckNoSync THEN held ELSE holds
    /\ Commit(Without(db), TRUE)
    \* Nor may the next power loss bring the file back.
    /\ wrong' = (wrong \/ Live(holds) \/ Live(held'))
    /\ checked' = TRUE
    /\ UNCHANGED <<outside, holds, durable, pend, retry, linkable, run, clean,
                   muts>>

Next ==
    \/ \E p \in Places : Resolve(p) \/ Link(p) \/ Remove(p)
    \/ Tmpfile \/ Phase3 \/ Sync \/ Stop \/ Crash \/ PowerLoss
    \/ StartTrusting \/ StartRecovering \/ Check

\* The daemon goes on, and orderly stops whose deletes succeed keep coming.
OrderlyFairness ==
    /\ WF_vars(Phase3) /\ SF_vars(StopWith(AtStop))
    /\ WF_vars(StartTrusting) /\ WF_vars(StartRecovering)

Spec == Init /\ [][Next]_vars
OrderlySpec == Spec /\ OrderlyFairness

-----------------------------------------------------------------------------
(* Properties.                                                             *)

TypeOK ==
    /\ holds \subseteq Places /\ held \subseteq Places
    /\ db.row \in BOOLEAN /\ db.cnt \in 0..(Cardinality(Places) + MaxMuts)
    /\ db.dent \in [Places -> {"unknown", "absent", "f"}]
    /\ db.dirty \subseteq {"f"} \cup Places
    /\ run \in {"up", "down"}

\* No live file's row goes by its count (Judge) or by the check.
NoLiveRowGoes == ~wrong

\* Reach witness: the check deletes a row.
CheckDeletesUnreached == ~checked

\* The recorded count of a file with a known name is never below its links. (One
\* with none may be below them once a power loss has undone a removal that the
\* database recorded; a removal finds its name first, which records the count
\* again.)
CountIsABound ==
    run = "up" /\ Named(db) => db.row /\ db.cnt >= Links(holds)

\* With no crash, the row of a gone file goes at the latest at the stop after
\* it, but for one whose count is above its links: a LINK failed and nothing has
\* read the file since.
RemovedRowsGo ==
    (db.row /\ ~Live(holds) /\ ~db.above)
        ~> (~db.row \/ Live(holds) \/ db.above)
=============================================================================
