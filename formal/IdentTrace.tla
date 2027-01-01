\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE IdentTrace -----------------------------
(***************************************************************************)
(* Trace validation for the identity model (ident.tla): is a recorded      *)
(* run's history of one nodeid's identity a behavior of the model's? The   *)
(* method is Trace.tla's (formal/README.md, "Trace validation"): one step  *)
(* per event, constrained by what the event observed; the trace is valid   *)
(* iff some behavior matches every event, and then TLC's search depth is   *)
(* the number of events plus one.                                          *)
(*                                                                         *)
(* A trace is one nodeid's: the recorder (dcfs/testonly/trace_recorder.cc, *)
(* made with `identities`) begins it at the entry reply dcfs counts first, *)
(* and writes a line for each entry reply (the generation it carried),     *)
(* each FORGET (the lookups left), each reopen of its handle               *)
(* (IdentityResolved: the outcome, and how what it reached compares with   *)
(* the row), its row going, DESTROY and the starts. Each line carries      *)
(* whether the row exists and whether its birth time is known (st.bt).     *)
(*                                                                         *)
(* What it checks, in ident.tla's terms: a nodeid's replies carry one      *)
(* generation per incarnation (NoBadInode, OneHandleOneObject for its own  *)
(* references); a nodeid whose row went is never handed out again (today's *)
(* identity, Target = FALSE: its AUTOINCREMENT row id); if its nodeid is   *)
(* the backing inode number, which comes back (the begin line says         *)
(* "derived", or Target = TRUE: trace_tests/ident_target.cfg), it may come *)
(* back once the kernel holds no inode for it, with any generation. Target *)
(* is ident.tla's constant for that choice; it is not a dcfs setting. A    *)
(* reopen is served exactly when ident.tla's identity check (SameObject,   *)
(* or anything with BugSkipVerify) says the object it reached is the       *)
(* row's, and a stale or mismatched one makes the row go before anything   *)
(* else happens to the nodeid (ForgetStale). The comparison outcomes       *)
(* ("same", "other", "unknown") stand for abstract identities: the row's   *)
(* fields are 1 (known) or 0 (unknown), the reached object's 1 (the same), *)
(* 2 (another) or 0. Whether a stale handle's object was freed or recycled *)
(* is free. ident.tla's own variables stay at their initial values.        *)
(* Attribute refreshes (Refresh and RefreshRoot) keep a known row birth    *)
(* time (ident.tla:KnownBtimeKept, KnownRootBtimeKept).                    *)
(***************************************************************************)
EXTENDS ident, Json, IOUtils, Naturals, Sequences, TLC

Log == ndJsonDeserialize(IOEnv.DCFS_TRACE)
Events == SubSeq(Log, 2, Len(Log))
NumEvents == Len(Log) - 1

\* Empty values for ident.tla's own (unused) constants.
TraceNames == [n \in {} |-> None]
TraceInts == [o \in {} |-> 0]

VARIABLES
    row,    \* the traced nodeid has a row
    rowBt,  \* its birth time is "known" or "unknown"
    gone,   \* ... which went during the trace
    fgen,   \* the generation its replies carried ("" before the first)
    held,   \* the kernel holds an inode for it (dcfs counted lookups)
    stale,  \* a reopen answered ESTALE: its row must go next
    retired, \* its row went (a "gone" line) while the kernel held it, not
             \* after a stale or mismatched reopen (see T_IdReply)
    named,  \* a LINK named the retired object again without recording it
            \* (T_IdRelinkUnrecorded), and its row is not back
    l       \* the next event

traceVars == <<row, rowBt, gone, fgen, held, stale, retired, named, l>>

E == Events[l]
Ev(name) == l <= NumEvents /\ E.ev = name
Has(e, f) == f \in DOMAIN e

\* Whether the traced nodeid is the backing inode number, which comes back:
\* the begin line says so ("derived"; a row id that counts up, of a backing
\* whose handles dcfs does not read, has none), or the configuration does.
ComesBack == Target \/ (Has(Log[1], "derived") /\ Log[1].derived)

\* What the code has equals the model's: the row, and dcfs's lookup count
\* where the line has it. Old logs omit st.bt, leaving rowBt free.
StepAny ==
    /\ row' = E.st.row
    /\ rowBt' \in {"known", "unknown"}
    /\ Has(E.st, "bt") => rowBt' = E.st.bt
    /\ Has(E.st, "lk") => (held' = (E.st.lk > 0))
    /\ l' = l + 1
    /\ UNCHANGED vars

\* A known birth time becomes unknown only where the object goes (a "gone"
\* line has no row) or its row is new (the row was gone), or at a start, a
\* restart, a crash or DESTROY (T_IdRun: a start's rollback may forget it).
\* So a refresh whose line was left out cannot hide a lost one: the next
\* line of any kind shows it.
KeepsBt == (row /\ E.st.row /\ rowBt = "known" /\ Has(E.st, "bt"))
           => E.st.bt = "known"

Step == StepAny /\ KeepsBt

TraceInit ==
    /\ Init
    /\ row = Log[1].st.row
    /\ rowBt \in {"known", "unknown"}
    /\ Has(Log[1].st, "bt") => rowBt = Log[1].st.bt
    /\ gone = FALSE /\ fgen = "" /\ held = FALSE /\ stale = FALSE
    /\ retired = FALSE /\ named = FALSE
    /\ l = 1

\* An entry reply (LOOKUP, a READDIRPLUS entry, LOOKUP of "." or "..",
\* LINK, CREATE, TMPFILE): the row exists and the generation is the one every
\* earlier reply carried. A row id whose row went is never handed out again. A
\* nodeid that is the backing inode number comes back (ComesBack): after its
\* row went (gone) and the kernel holds no inode for it, a reply begins a new
\* incarnation with any generation; while the kernel still holds one, only its
\* own generation is handed out.
\* (A row that went while the kernel held the nodeid may come back under it
\* with its own generation, by a LINK ("link") or a resolve ("lookup", a
\* READDIRPLUS entry's too): a retired object's relink, ident.tla's Relink
\* and RelinkUnrecorded; row F3004. Not after a stale or mismatched
\* reopen, and not by any other reply. What this accepts is wider than the
\* relink: a "gone" line says nothing of its cause (InodeForgotten), so
\* `retired` is also set by a row invalidated because the backing reused
\* its inode number (UpsertInode's stale rows) and by a retirement that
\* kept no removed record (RetiredInMemory keeps one only with a held
\* descriptor, a row and lookups), after which no relink can come: exact
\* only once the line says whether a record was kept (row F3008). The
\* last FORGET and a reset need not clear `retired`: Relinks also needs
\* `held`, which only a reply sets again, and a reply clears `retired`.)
Relinks(e) == retired /\ held /\ e.fgen = fgen /\ e.via \in {"link", "lookup"}
T_IdReply ==
    /\ Ev("reply") /\ ~stale
    /\ ComesBack \/ ~gone \/ Relinks(E)
    /\ E.st.row /\ E.fgen # ""
    /\ fgen = "" \/ fgen = E.fgen \/ (gone /\ ~held)
    /\ fgen' = E.fgen /\ held' = TRUE /\ gone' = FALSE /\ retired' = FALSE
    /\ named' = FALSE
    /\ UNCHANGED stale
    /\ Step

\* The LINK of a retired object whose record failed after the linkat
\* (ident.tla's RelinkUnrecorded, row F3291): the reply carries the nodeid's
\* own generation, from the removed record, and there is still no row.
T_IdRelinkUnrecorded ==
    /\ Ev("reply") /\ ~stale /\ gone /\ Relinks(E) /\ E.via = "link"
    /\ ~E.st.row
    /\ held' = TRUE /\ named' = TRUE
    /\ UNCHANGED <<gone, fgen, stale, retired>>
    /\ Step

\* Such an object's row comes back with the next resolve of its name, also one
\* with no entry reply (an unlink's: ident.tla's Upsert), or with the last
\* FORGET or DESTROY (Evict, LetGo). The line that shows it ends what the
\* row's going began. The kernel's letting go ends the record, back or not.
Back == named /\ E.st.row
RowMayBeBack ==
    /\ gone' = (gone /\ ~Back) /\ retired' = (retired /\ ~Back)
    /\ named' = (named /\ ~Back /\ held')

\* A FORGET (or a FORGET_MULTI entry): the lookups left.
T_IdForget ==
    /\ Ev("forget") /\ ~stale
    /\ UNCHANGED <<fgen, stale>>
    /\ Step
    /\ RowMayBeBack

\* The abstract identities a resolve line's comparisons stand for.
RowSide(c) == IF c = "unknown" THEN 0 ELSE 1
FoundSide(c) == CASE c = "same" -> 1 [] c = "other" -> 2 [] OTHER -> 0
\* ident.tla's decision for a handle that reached an object (Resolve).
Served(e) ==
    BugSkipVerify \/
    SameObject([ino |-> 1, gen |-> RowSide(e.gen), bt |-> RowSide(e.bt)],
               [ino |-> FoundSide(e.ino), gen |-> FoundSide(e.gen),
                bt |-> FoundSide(e.bt)])

\* A reopen of its handle (OpenNode): a stale handle (its object freed, or
\* recycled with another generation in the handle), or an object it
\* reached, served exactly when the identity check says it is the row's. The
\* row may be one that a LOOKUP of "." has just made for a handle whose nodeid
\* the kernel does not hold (RecordByNumber), whose reply is still to come.
MadeForHandle == ComesBack /\ gone /\ ~held
T_IdResolve ==
    /\ Ev("resolve") /\ ~stale /\ (row \/ MadeForHandle \/ Back)
    /\ IF E.outcome = "stale_handle" THEN TRUE
       ELSE (E.outcome = "served") = Served(E)
    /\ stale' = (E.outcome # "served")
    /\ UNCHANGED <<fgen, held>>
    /\ RowMayBeBack
    /\ Step

(***************************************************************************)
(* A committed WriteAttrs of this row (Refresh or RefreshRoot). Unlike a   *)
(* reply's new row or a start's rollback, it must keep a known birth time  *)
(* (ident.tla:KnownBtimeKept, KnownRootBtimeKept).                         *)
(***************************************************************************)
T_IdRefresh ==
    /\ Ev("refresh") /\ ~stale /\ row
    /\ Has(E.st, "bt")  \* a refresh line exists to carry it
    /\ rowBt = "known" => E.st.bt = "known"
    /\ UNCHANGED <<gone, fgen, held, stale, retired, named>>
    /\ Step

\* Its row goes (InodeForgotten): after a stale or mismatched reopen
\* (ForgetStale), or otherwise while the kernel holds it (`retired`).
T_IdGone ==
    /\ Ev("gone") /\ row /\ ~E.st.row
    /\ gone' = TRUE /\ stale' = FALSE
    /\ retired' = (~stale /\ held) /\ named' = FALSE
    /\ UNCHANGED <<fgen, held>>
    /\ Step

\* DESTROY, a crash, a restart, a start: the kernel holds no inode any
\* more; the row stays (a daemon crash keeps the database).
T_IdRun ==
    /\ \/ Ev("destroy") \/ Ev("crash") \/ Ev("restart") \/ Ev("start")
    /\ ~stale
    /\ Ev("restart") => ~held
    /\ held' = FALSE
    /\ RowMayBeBack
    /\ UNCHANGED <<fgen, stale>>
    /\ StepAny

TraceNext == T_IdReply \/ T_IdRelinkUnrecorded \/ T_IdForget \/ T_IdResolve
             \/ T_IdRefresh \/ T_IdGone \/ T_IdRun
=============================================================================
