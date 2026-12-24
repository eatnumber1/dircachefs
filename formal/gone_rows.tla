\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE gone_rows -----------------------------
(***************************************************************************)
(* The rows of objects that are gone (row F3078): each goes in the end,    *)
(* and no live object's row goes on missing knowledge. README.md, "The     *)
(* gone rows model".                                                       *)
(*                                                                         *)
(* A removal's phase 3 deletes the row, but its delete may be refused, it  *)
(* may be unable to read the object, and a crash or power loss may come    *)
(* first. The handle then says ESTALE, and so may a live object's that the *)
(* backing cannot read (docs/design.md, "Matching a row to a backing       *)
(* object"): ESTALE is no proof. Three rules find the gone ones:           *)
(*  1. A removal records what it knows. The recorded link count is never   *)
(*     below the object's (a LINK raises it in its phase 1), so a removal  *)
(*     that cannot read the object takes one off, and at 0 the row goes. A *)
(*     refused delete is tried again at the next removal and at the stop.  *)
(*  2. The removal of an object's only link says so in phase 1 (`sole`):   *)
(*     every link the object has is then at a name the cache can still     *)
(*     ask about, or, once a power loss undid more, in a directory it gave *)
(*     back. A recovering start notes the dirty rows that say ESTALE, and  *)
(*     the rows an earlier one kept (`kept`), and decides after its        *)
(*     re-read: one with `sole` goes if no such name holds the object, and *)
(*     only if every read succeeded and no directory unknown to the cache  *)
(*     was seen. Else it is kept.                                          *)
(*  3. A start that recovers and finds every named directory's listing     *)
(*     complete, with no name unknown, drops every row no name holds. With *)
(*     a directory it never lists (dcfs.mountpoints), only directories'.   *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - A file f and a directory g; the directories A and B, always there,   *)
(*    with a place for one name each, and g with one. The start is any     *)
(*    tree of them (AllTrees). Requests are served one at a time; a        *)
(*    mutation is its phase 1 and syscall, then phase 3.                   *)
(*  - An inode number is never used again (gone_rows.tla has no numbers):  *)
(*    the code compares handles where it may be.                           *)
(*  - A power loss leaves the backing in any state since the last syncfs,  *)
(*    and the database in any since its last durable commit, separately.   *)
(*  - Opens, the kernel's references and the rows a dead mount may reach   *)
(*    are lifetime.tla's and dcfs_steps.tla's: nothing here holds f open.  *)
(*  - Any read by the start may fail, and any live object may say ESTALE.  *)
(*  - The rows an orderly stop leaves carried are recovered here by a      *)
(*    later crash with the others: a superset of what the code recovers.   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    MaxMuts,       \* bound on mutations
    InitHolds,     \* what the places may hold at the start
    Crashes,       \* the daemon may crash, or a stop's deletes be refused
    PowerLosses,   \* a power loss may come
    Covered,       \* the roots never listed, nor changed through dcfs: a name
                   \* of dcfs.mountpoints
    Bugs           \* the bugs put back, by name: known_bugs/gone_rows_* each
                   \* puts back the one it is named after

\* A LINK's phase 1 leaves the recorded count.
BugLinkNotCounted == "link_not_counted" \in Bugs
\* Rule 1 without the count of an unread removal.
BugNoCountOff == "no_count_off" \in Bugs
\* A refused delete is not tried again.
BugNoRetry == "no_retry" \in Bugs
\* Rule 2 asks for a count of 1, not for `sole`.
BugCountForSole == "count_for_sole" \in Bugs
\* Rule 2 decides whatever failed.
BugFailedReadsIgnored == "failed_reads_ignored" \in Bugs
\* Rule 2 asks only the names marked unknown.
BugForgottenDirsUnread == "forgotten_dirs_unread" \in Bugs
\* Rule 2 decides past a directory that says ESTALE and has a name.
BugUnreadDirIgnored == "unread_dir_ignored" \in Bugs
\* A directory first found since is not asked.
BugFoundDirNotAsked == "found_dir_not_asked" \in Bugs
\* Rule 2 decides past a directory it sees and has no row of.
BugUnrowedDirIgnored == "unrowed_dir_ignored" \in Bugs
\* A kept row is decided no more, once it is not dirty.
BugKeptOnce == "kept_once" \in Bugs
\* A row whose probe failed is taken for one whose object was reached.
BugUnprobedLost == "unprobed_lost" \in Bugs
\* No rule 3.
BugNoWhole == "no_whole" \in Bugs
\* Rule 3 whatever names are unknown.
BugWholeUnknown == "whole_unknown" \in Bugs
\* Rule 3 for files too, past a covered directory.
BugCoveredIgnored == "covered_ignored" \in Bugs

Files == {"f"}
Objs == {"f", "g"}
Places == {"a", "b", "c"}
Roots == {"A", "B"}
Dirs == Roots \cup {"g"}
DirOf(p) == CASE p = "a" -> "A" [] p = "b" -> "B" [] OTHER -> "g"
In(d) == {p \in Places : DirOf(p) = d}
None == "none"

VARIABLES
    holds,   \* holds[p]: the backing's object at place p, or None
    held,    \* the backing states a power loss may leave
    db,      \* the database
    dbs,     \* the database states a power loss may leave
    durable, \* the inodes whose dirty mark is durable (dirty.durable)
    pend,    \* the mutation between its syscall and its phase 3
    retry,   \* the rows whose delete was refused (in memory)
    linkable, \* f is an O_TMPFILE file held open that no link has named yet
    run,     \* "up", "down", "reread" (recovered and probed), "decide"
    clean,   \* the last run stopped in order, and no power loss came since
    noted,   \* the recovered rows whose handles say ESTALE
    unprobed, \* the recovered rows whose probe failed
    listed,  \* the dirty directories whose listing was complete
    failed,  \* a read of this start failed
    wrong,   \* a live object's row went (history)
    muts     \* mutations so far

vars == <<holds, held, db, dbs, durable, pend, retry, linkable, run, clean,
          noted, unprobed, listed, failed, wrong, muts>>
starting == <<noted, unprobed, listed, failed>>

(* The database:                                                           *)
(*   row    the objects with a row                                         *)
(*   cnt    f's recorded link count                                        *)
(*   sole   the objects whose removal's phase 1 found their only link: in  *)
(*          that phase 1's own commit, so it is there before the syscall.  *)
(*          A LINK's phase 1 takes it back (but says it of an O_TMPFILE    *)
(*          file, whose first link is then its only one), and so does      *)
(*          whatever finds a name of the object again (a failed removal's  *)
(*          re-resolve). A failed removal whose name is not found again    *)
(*          keeps it, which is still so: the object's one link is at that  *)
(*          unknown name. One a power loss takes (a phase 1 whose marks    *)
(*          were durable already commits without a sync) only leaves the   *)
(*          row to rule 3.                                                 *)
(*   kept   the rows of `sole` that a start could not decide               *)
(*   dent   each place's name: "norow", "unknown", "absent" or the object  *)
(*   comp   the directories whose listing is complete                      *)
(*   forgot the directories whose listing may have been forgotten          *)
(*          (epoch > 0): by a recovery, or with the directory's row, for   *)
(*          one first found by a recovering start or while a row is kept   *)
(*   dirty  the dirty set                                                  *)
(*   undone (checking only) the objects removed whole whose names a power  *)
(*          loss gave back, until the cache finds one again                *)

\* Every tree of f and g, but for A and B changed for each other: f anywhere,
\* with up to three links, or not yet made; g in B, or not there. The
\* configurations share them out.
AllTrees ==
    {h \in [Places -> Objs \cup {None}] :
        /\ h["a"] # "g" /\ h["c"] # "g"
        /\ h["b"] # "g" => h["c"] = None
        /\ ~(h["a"] = None /\ h["b"] = "f")}
NoDirTrees == {h \in AllTrees : h["b"] # "g"}
FileInDirTrees == {h \in AllTrees : h["b"] = "g" /\ h["c"] = "f"}
OnlyInDirTrees == {h \in FileInDirTrees : h["a"] = None}
FileByDirTrees =={h \in AllTrees : h["b"] = "g" /\ h["c"] = None}
\* With B covered: f there, and g and another link of f anywhere.
CoveredTrees ==
    {h \in [Places -> Objs \cup {None}] :
        /\ h["b"] = "f" /\ h["c"] # "g"
        /\ h["a"] # "g" => h["c"] = None}

Known(d, p) == d.dent[p] \in Objs \cup {"absent"}

Links(h, o) == Cardinality({p \in Places : h[p] = o})
Live(h, o) == Links(h, o) > 0
Named(d, o) == \E p \in Places : d.dent[p] = o

\* The directories there are: the roots, and g while it has a name.
Exists(h, d) == d \in Roots \/ Live(h, d)
HasRow(d, dir) == dir \in Roots \cup d.row

\* The rows of `gone` deleted: their names unknown (inodes_delete_unknowns),
\* g's own names with it (the foreign keys).
Without(d, gone) ==
    [d EXCEPT !.row = @ \ gone, !.sole = @ \ gone, !.dirty = @ \ gone,
              !.kept = @ \ gone, !.comp = @ \ gone, !.forgot = @ \ gone,
              !.dent = [p \in Places |->
                          IF DirOf(p) \in gone THEN "norow"
                          ELSE IF @[p] \in gone THEN "unknown" ELSE @[p]]]

\* Place p recorded as the backing has it (a listing's, or a resolve's). A
\* directory first found while a row's object may be in one that a power loss
\* gave back, `starting` or as long as a row is kept, may have been it.
RecordedAt(d, ps, recovering) ==
    LET found == {holds[p] : p \in ps} \ {None}
        may == (recovering \/ d.kept # {}) /\ ~BugFoundDirNotAsked IN
    [d EXCEPT !.row = @ \cup found,
              !.forgot = IF may THEN @ \cup ((found \cap Dirs) \ d.row) ELSE @,
              !.cnt = IF "f" \in found THEN Links(holds, "f") ELSE @,
              !.sole = @ \ found,
              !.kept = @ \ found,
              !.undone = @ \ found,
              !.dent = [p \in Places |->
                          IF p \notin ps THEN @[p]
                          ELSE IF holds[p] = None THEN "absent"
                          ELSE holds[p]]]
Recorded(d, ps) == RecordedAt(d, ps, FALSE)

\* A commit: durable or not.
Commit(d, sync) ==
    /\ db' = d
    /\ dbs' = IF ~PowerLosses \/ sync THEN {d} ELSE dbs \cup {d}
\* The backing changed.
Change(h) ==
    /\ holds' = h
    /\ held' = IF PowerLosses THEN held \cup {h} ELSE {h}
\* Rows of live objects deleted: wrong, but for one whose last name a power
\* loss gave back after dcfs had removed it.
Judge(gone) ==
    wrong' = (wrong \/ \E o \in gone \ db.undone : Live(holds, o))

NoPend == [kind |-> "none"]
Up == run = "up" /\ pend = NoPend

Init ==
    /\ holds \in InitHolds
    /\ held = {holds}
    /\ db = [row |-> {}, cnt |-> 0, sole |-> {}, kept |-> {},
             dent |-> [p \in Places |-> "norow"], comp |-> {},
             forgot |-> {}, dirty |-> {}, undone |-> {}]
    /\ dbs = {db}
    /\ durable = {}
    /\ pend = NoPend
    /\ retry = {} /\ linkable = FALSE
    /\ run = "up"
    /\ clean = FALSE
    /\ noted = {} /\ unprobed = {} /\ listed = {} /\ failed = FALSE
    /\ wrong = FALSE
    /\ muts = 0

-----------------------------------------------------------------------------
(* Requests.                                                               *)

\* A listing of a directory, or a resolve of its unknown names.
List(d) ==
    /\ Up /\ Exists(holds, d) /\ HasRow(db, d) /\ d \notin Covered
    /\ ~(d \in db.comp /\ \A p \in In(d) : Known(db, p))
    /\ Commit([Recorded(db, In(d)) EXCEPT !.comp = @ \cup {d}], FALSE)
    /\ UNCHANGED <<holds, held, durable, pend, retry, linkable, run, clean,
                   starting, wrong, muts>>

\* A listing that a mutation of the directory overlapped (dcfs.tla: only
\* requests served together make one): rows, and no names (RecordChild).
ListRaced(d) ==
    /\ Up /\ Exists(holds, d) /\ HasRow(db, d) /\ d \notin db.comp \cup Covered
    /\ LET l == Recorded(db, In(d)) IN
       Commit([db EXCEPT !.row = l.row, !.cnt = l.cnt, !.forgot = l.forgot],
              FALSE)
    /\ UNCHANGED <<holds, held, durable, pend, retry, linkable, run, clean,
                   starting, wrong, muts>>

\* Phase 1: its inodes dirty, durably unless their marks are already.
Phase1(d, ids) ==
    /\ Commit([d EXCEPT !.dirty = @ \cup ids], ~(ids \subseteq durable))
    /\ durable' = durable \cup ids
Unknown(d, ps) ==
    [d EXCEPT !.dent = [p \in Places |-> IF p \in ps THEN "unknown" ELSE @[p]]]

Begin(m) ==
    /\ Up /\ muts < MaxMuts /\ muts' = muts + 1
    /\ pend' = m
    /\ UNCHANGED <<run, clean, starting, wrong>>
\* The syscall happened, or did not (it failed, or was interrupted) and
\* phase 1's records stay.
Syscall(m, h) == \/ Begin(m) /\ Change(h)
                 \/ Begin(NoPend) /\ UNCHANGED <<holds, held>>

\* TMPFILE: f made, with no name; its row says 0 links and is dirty. (Where the
\* tree and its history have no f yet: each object is made once.)
Tmpfile ==
    /\ \A h \in held : ~Live(h, "f")
    /\ \A d \in dbs : "f" \notin d.row
    /\ Begin(NoPend)
    /\ Commit([db EXCEPT !.row = @ \cup {"f"}, !.cnt = 0,
                         !.dirty = @ \cup {"f"}], FALSE)
    /\ linkable' = TRUE
    /\ UNCHANGED <<holds, held, durable, retry>>

\* LINK of f to place p. Only an object with a name can be linked, or an
\* O_TMPFILE file until its first link. The count is raised before it.
Link(p) ==
    /\ "f" \in db.row
    /\ Live(holds, "f") \/ linkable
    /\ holds[p] = None /\ db.dent[p] \notin Objs
    /\ Exists(holds, DirOf(p)) /\ HasRow(db, DirOf(p))
    /\ DirOf(p) \notin Covered
    /\ Phase1([Unknown(db, {p}) EXCEPT
                 !.cnt = IF BugLinkNotCounted THEN @ ELSE @ + 1,
                 !.sole = IF db.cnt = 0 THEN @ \cup {"f"} ELSE @ \ {"f"},
                 !.kept = @ \ {"f"}],
              {"f", DirOf(p)})
    /\ Syscall([kind |-> "link", p |-> p, o |-> "f"],
               [holds EXCEPT ![p] = "f"])
    /\ linkable' = (linkable /\ ~Live(holds', "f"))
    /\ UNCHANGED retry

\* UNLINK or RMDIR of place p, whose name is known (it is resolved first).
Remove(p) ==
    /\ holds[p] # None /\ db.dent[p] = holds[p]
    /\ holds[p] = "g" => holds["c"] = None
    /\ LET o == holds[p]
           only == o = "g" \/ db.cnt <= 1
       IN /\ Phase1([Unknown(db, {p}) EXCEPT
                       !.sole = IF only THEN @ \cup {o} ELSE @ \ {o},
                       !.kept = @ \ {o}],
                    {o, DirOf(p)})
          /\ Syscall([kind |-> "remove", p |-> p, o |-> o],
                     [holds EXCEPT ![p] = None])
    /\ UNCHANGED <<retry, linkable>>

\* RENAME of place p to q, which holds nothing (a rename over an object is
\* its removal and this). An exchange moves both objects and removes none, but
\* says of the one at its second name what a removal would: its only link is
\* then at one of two unknown names. (The second phase 1 here.)
Move(p, q) ==
    /\ holds[p] # None /\ db.dent[p] = holds[p]
    /\ holds[q] = None /\ db.dent[q] \notin Objs
    /\ Exists(holds, DirOf(q)) /\ HasRow(db, DirOf(q))
    /\ DirOf(q) \notin Covered \cup {holds[p]}
    /\ LET o == holds[p]
           only == o = "g" \/ db.cnt <= 1
       IN
       /\ \/ Phase1(Unknown(db, {p, q}), {o, DirOf(p), DirOf(q)})
          \/ Phase1([Unknown(db, {p, q}) EXCEPT
                       !.sole = IF only THEN @ \cup {o} ELSE @ \ {o},
                       !.kept = @ \ {o}],
                    {o, DirOf(p), DirOf(q)})
       /\ Syscall([kind |-> "move", p |-> p, q |-> q, o |-> o],
                  [holds EXCEPT ![p] = None, ![q] = o])
    /\ UNCHANGED <<retry, linkable>>

\* Any other mutation of an object, by its nodeid: its row dirty.
Touch(o) ==
    /\ o \in db.row /\ Live(holds, o) /\ o \notin db.dirty
    /\ Phase1(db, {o})
    /\ Begin(NoPend)
    /\ UNCHANGED <<holds, held, retry, linkable>>

\* What phase 3 records of the names.
Names3(d) ==
    [d EXCEPT !.dent =
       [p \in Places |->
          CASE pend.kind = "link" /\ p = pend.p -> pend.o
            [] pend.kind = "move" /\ p = pend.q -> pend.o
            [] pend.kind \in {"remove", "move"} /\ p = pend.p -> "absent"
            [] OTHER -> @[p]]]

\* A delete of rows, which the database may refuse: they are kept in mind.
Settled(d, gone) ==
    \/ /\ Commit(Without(d, gone), FALSE)
       /\ retry' = retry \ gone
       /\ Judge(gone)
    \/ /\ gone # {}
       /\ Commit(d, FALSE)
       /\ retry' = IF BugNoRetry THEN {} ELSE retry \cup gone
       /\ UNCHANGED wrong

\* Phase 3 with the object read (a directory's removal reads nothing).
Phase3Read ==
    LET d == [Names3(db) EXCEPT
                !.cnt = IF pend.o = "f" THEN Links(holds, "f") ELSE @]
    IN Settled(d, (IF Live(holds, pend.o) THEN {} ELSE {pend.o})
                  \cup (IF pend.kind = "remove" THEN retry ELSE {}))
\* ... with the object not read (EMFILE, an I/O error, a bare ESTALE).
Phase3Unread ==
    /\ pend.o = "f"
    /\ LET off == pend.kind = "remove" /\ ~BugNoCountOff /\ db.cnt > 0
           d == [Names3(db) EXCEPT !.cnt = IF off THEN @ - 1 ELSE @]
       IN Settled(d, IF off /\ d.cnt = 0 THEN {"f"} ELSE {})
\* ... whose transaction failed whole.
Phase3Failed ==
    /\ retry' = IF pend.kind = "remove" /\ ~Live(holds, pend.o) /\ ~BugNoRetry
                THEN retry \cup {pend.o} ELSE retry
    /\ UNCHANGED <<db, dbs, wrong>>
Phase3 ==
    /\ run = "up" /\ pend # NoPend
    /\ Phase3Read \/ Phase3Unread \/ Phase3Failed
    /\ pend' = NoPend
    /\ UNCHANGED <<holds, held, durable, linkable, run, clean, starting, muts>>

\* A sync point.
Sync ==
    /\ Up /\ db.dirty # {}
    /\ held' = {holds}
    /\ Commit([db EXCEPT !.dirty = {}], FALSE)
    /\ durable' = {}
    /\ UNCHANGED <<holds, pend, retry, linkable, run, clean, starting, wrong,
                   muts>>

-----------------------------------------------------------------------------
(* The stop, a crash and the start.                                        *)

Down ==
    /\ run' = "down" /\ pend' = NoPend /\ retry' = {} /\ durable' = {}
    /\ linkable' = FALSE /\ noted' = {} /\ unprobed' = {} /\ listed' = {}
    /\ failed' = FALSE

\* An orderly stop: the deletes of `gone` (the refused ones, unless they are
\* refused again), then the checkpoint.
StopWith(gone) ==
    /\ Up
    /\ LET d == Without(db, gone) IN db' = d /\ dbs' = {d}
    /\ Judge(gone)
    /\ clean' = TRUE
    /\ Down
    /\ UNCHANGED <<holds, held, muts>>

\* The rows a stop deletes: the refused ones, and an O_TMPFILE file's that no
\* link named, by its last release.
AtStop == retry \cup IF linkable THEN {"f"} ELSE {}
\* (A stop whose deletes are refused leaves the rows as a crash would: not
\* where there are no crashes.)
Stop == StopWith(AtStop) \/ (Crashes /\ StopWith({}))

Crash ==
    /\ Crashes /\ run # "down" /\ clean' = FALSE
    /\ Down
    /\ UNCHANGED <<holds, held, db, dbs, wrong, muts>>

PowerLoss ==
    /\ PowerLosses /\ clean' = FALSE
    /\ \E d \in dbs, h \in held :
         /\ db' = [d EXCEPT !.undone = {o \in Objs : Live(h, o)
                       /\ (o \in @ \/ ~Live(holds, o))}]
         /\ dbs' = {db'}
         /\ holds' = h /\ held' = {h}
    /\ Down
    /\ UNCHANGED <<wrong, muts>>

\* The sweep of every start (ForgetUnnamedRows).
Swept(d) == IF d.cnt = 0 /\ ~Named(d, "f") THEN d.row \cap {"f"} ELSE {}

\* The start after an orderly stop on the same boot forgets nothing.
StartTrusting ==
    /\ run = "down" /\ clean
    /\ Commit(Without(db, Swept(db)), TRUE)
    /\ Judge(Swept(db))
    /\ run' = "up" /\ clean' = FALSE
    /\ UNCHANGED <<holds, held, durable, pend, retry, linkable, starting,
                   muts>>

\* RecoverDirty: a dirty directory's names forgotten and its listing not
\* complete; a dirty object's names elsewhere unknown.
Recovered(d) ==
    [d EXCEPT !.comp = @ \ d.dirty,
              !.forgot = @ \cup (d.dirty \cap Dirs),
              !.dent = [p \in Places |->
                          IF DirOf(p) \in d.dirty THEN "norow"
                          ELSE IF @[p] \in d.dirty THEN "unknown" ELSE @[p]]]

\* Any other start: the recovery, the sweep, then the probe of the dirty
\* rows, which notes those that say ESTALE: every gone one, and any live
\* one that the backing cannot read. The probe itself may fail (EMFILE, EIO):
\* of f here (a g that fails is one whose listing's re-read fails).
StartRecovering ==
    /\ run = "down" /\ ~clean
    /\ LET r == Recovered(db)
           d == Without(r, Swept(r))
           gone == {o \in d.dirty \cap d.row : ~Live(holds, o)}
       IN /\ Commit(d, TRUE)
          /\ Judge(Swept(r))
          /\ listed' = db.comp \cap db.dirty
          /\ \E n \in SUBSET (d.dirty \cap d.row),
                u \in SUBSET (d.dirty \cap d.row \cap {"f"}) :
               /\ gone \subseteq n \cup u /\ n \cap u = {}
               /\ noted' = n /\ unprobed' = u
    /\ run' = "reread" /\ failed' = FALSE
    /\ UNCHANGED <<holds, held, durable, pend, retry, linkable, clean, muts>>

\* The re-read (RereadRecovered): the unknown names of complete listings,
\* and the listings forgotten, of the directories the probe reached. Each
\* directory's reads succeed (it is in ok) or fail.
RereadWith(ok) ==
    /\ run = "reread"
    /\ LET dirs == {d \in Dirs \ (noted \cup Covered) :
                      HasRow(db, d) /\ Exists(holds, d)}
           todo == {d \in dirs :
                      \/ d \in listed
                      \/ /\ d \in db.comp
                         /\ \E p \in In(d) : db.dent[p] = "unknown"}
           done == todo \cap ok
       IN /\ Commit([RecordedAt(db, UNION {In(d) : d \in done}, TRUE) EXCEPT
                       !.comp = @ \cup done], FALSE)
          /\ failed' = (todo # done)
    /\ run' = "decide"
    /\ UNCHANGED <<holds, held, durable, pend, retry, linkable, clean, noted,
                   unprobed, listed, wrong, muts>>
Reread == \E ok \in SUBSET Dirs : RereadWith(ok)

\* Rule 2: of the rows noted, and the ones an earlier start kept.
ToDecide == (noted \cup IF BugKeptOnce THEN {} ELSE db.kept) \cap db.row
\* The directories that may hold a name the cache lost track of: not complete,
\* and forgotten once (every dirty one was, by the recovery) or with an unknown
\* name. Each is read once (its names and their inode numbers), but for those
\* to be decided themselves.
Asked ==
    {d \in Dirs \ ToDecide :
        /\ HasRow(db, d) /\ d \notin db.comp
        /\ \/ \E p \in In(d) : db.dent[p] = "unknown"
           \/ ~BugForgottenDirsUnread /\ d \in db.forgot}
Seen(o) == \E p \in Places : DirOf(p) \in Asked /\ holds[p] = o
Lost(o) ==
    /\ ~Seen(o)  \* (and it has no name in the cache: UndecidedHaveNoName)
    /\ IF BugCountForSole THEN o = "g" \/ db.cnt <= 1 ELSE o \in db.sole
\* A name that cannot be asked.
Unread(ok) ==
    \/ ~ok
    \/ \E p \in Places : db.dent[p] = "unknown" /\ DirOf(p) \in db.comp
\* A directory that is to be decided and may be there, or one seen in another
\* that the cache has no row of (or a dirty one, which may be an older one's):
\* it may hold any.
Hidden ==
    \/ "g" \in {o \in ToDecide : ~Lost(o)} /\ ~BugUnreadDirIgnored
    \/ Seen("g") /\ "g" \notin db.row \ db.dirty /\ ~BugUnrowedDirIgnored
DecidedGone(ok) ==
    IF (Unread(ok) /\ ~BugFailedReadsIgnored) \/ Hidden
    THEN {} ELSE {o \in ToDecide : Lost(o)}

\* Rule 3: every row no name holds, if the tree is known whole: each directory
\* there (a root, or one with a name) is complete, with no name unknown. (One
\* with no name left may keep unknown names of its own: nothing is there.) A
\* covered one is never listed, and may hold a file's other link.
WholeKnown(d) ==
    \A dir \in Dirs \ Covered :
        dir \in Roots \/ Named(d, dir) =>
            /\ dir \in d.comp
            /\ BugWholeUnknown \/ \A p \in In(dir) : d.dent[p] # "unknown"
WholeGone(d) ==
    IF ~BugNoWhole /\ WholeKnown(d)
    THEN {o \in d.row : /\ ~Named(d, o)
                        /\ o = "g" \/ Covered = {} \/ BugCoveredIgnored}
    ELSE {}

\* What a start decided not to be gone is kept, for the next that recovers;
\* and so is a row whose probe failed. Any other dirty row's object was
\* reached, and `sole` goes.
KeptRows(d) ==
    LET left == noted \cup IF BugUnprobedLost THEN {} ELSE unprobed IN
    [d EXCEPT !.kept = (@ \cup left) \cap d.sole,
              !.sole = @ \ (d.dirty \ (left \cup d.kept))]
DecideWith(ok) ==
    /\ run = "decide"
    /\ LET first == DecidedGone(ok)
           d == KeptRows(Without(db, first))
           second == WholeGone(d)
       IN /\ Commit(Without(d, second), FALSE)
          /\ Judge(first \cup second)
    /\ run' = "up" /\ noted' = {} /\ unprobed' = {} /\ listed' = {}
    /\ failed' = FALSE
    /\ UNCHANGED <<holds, held, durable, pend, retry, linkable, clean, muts>>
Decide == DecideWith(TRUE) \/ DecideWith(FALSE)

Next ==
    \/ \E d \in Dirs : List(d) \/ ListRaced(d)
    \/ \E p \in Places : Link(p) \/ Remove(p)
    \/ \E p, q \in Places : Move(p, q)
    \/ Tmpfile \/ \E o \in Objs : Touch(o)
    \/ Phase3 \/ Sync \/ Stop \/ Crash \/ PowerLoss
    \/ StartTrusting \/ StartRecovering \/ Reread \/ Decide

\* The daemon goes on, and orderly stops whose deletes succeed keep coming.
OrderlyFairness ==
    /\ WF_vars(Phase3) /\ SF_vars(StopWith(AtStop))
    /\ WF_vars(StartTrusting) /\ WF_vars(StartRecovering)
    /\ WF_vars(Reread) /\ WF_vars(Decide)

Spec == Init /\ [][Next]_vars
OrderlySpec == Spec /\ OrderlyFairness

-----------------------------------------------------------------------------
(* Properties.                                                             *)

TypeOK ==
    /\ holds \in [Places -> Objs \cup {None}]
    /\ db.row \subseteq Objs /\ db.sole \subseteq db.row
    /\ db.kept \subseteq db.sole /\ linkable \in BOOLEAN
    /\ db.cnt \in 0..(Cardinality(Places) + MaxMuts)
    /\ db.comp \subseteq Dirs /\ db.forgot \subseteq Dirs
    /\ db.dirty \subseteq Objs \cup Dirs
    /\ run \in {"up", "down", "reread", "decide"}

\* No row goes while its object has a name (Judge).
NoLiveRowGoes == ~wrong

\* The recorded count of an object with a known name is never below its links:
\* what a removal's phase 1 and an unread removal go by. (One with none may be
\* below them once a power loss has undone a removal the database recorded; a
\* removal finds its name first, which records the count again.)
CountIsABound ==
    run = "up" /\ Named(db, "f") => db.cnt >= Links(holds, "f")

\* Where rule 2 decides, no row with `sole` has a name in the cache: the recovery
\* made a dirty object's names unknown, and finding one takes `sole` back.
UndecidedHaveNoName ==
    run = "decide" => \A o \in ToDecide \cap db.sole : ~Named(db, o)

\* No knowledge is wrong: a known name in a directory that is there.
KnownIsTrue ==
    run = "up" /\ pend = NoPend =>
        \A p \in Places :
            (Known(db, p) /\ Exists(holds, DirOf(p)))
                => db.dent[p] = IF holds[p] = None THEN "absent" ELSE holds[p]

\* A row whose object is gone goes in the end, whatever left it, if starts
\* keep coming that recover, whose every read succeeds (none says ESTALE of a
\* live object), and at which every directory there has been listed.
GoodStart ==
    /\ DecideWith(TRUE) /\ ~failed
    /\ \A o \in noted : ~Live(holds, o)
    /\ \A d \in Dirs : Exists(holds, d) => d \in db.comp
\* The row of a removed object that a start came to decide, or kept, goes in the
\* end, dirty or not, whatever of the tree is listed, if starts keep coming that
\* can probe it and ask every name.
AskingStart == DecideWith(TRUE) /\ ~Unread(TRUE) /\ ~Hidden /\ unprobed = {}
KeptRowsGo ==
    []<><<AskingStart>>_vars =>
        \A o \in Objs :
            (/\ ~Live(holds, o)
             /\ \/ o \in db.kept
                \/ run = "decide" /\ o \in db.dirty \cap db.sole)
                ~> (o \notin db.row \/ Live(holds, o))
GoneRowsGo ==
    []<><<GoodStart>>_vars =>
        \A o \in Objs : (o \in db.row /\ ~Live(holds, o))
                            ~> (o \notin db.row \/ Live(holds, o))

\* With no crash, the row of an object whose only link a removal took goes at
\* the latest at the stop after it, whatever of the tree is known.
RemovedRowsGo ==
    \A o \in Objs :
        (o \in db.sole /\ ~Live(holds, o))
            ~> (o \notin db.row \/ Live(holds, o))
=============================================================================
