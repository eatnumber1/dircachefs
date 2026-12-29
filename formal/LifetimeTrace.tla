\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE LifetimeTrace ----------------------------
(***************************************************************************)
(* Trace validation for the lifetime model (lifetime.tla): is a recorded  *)
(* run's history of one nodeid a behavior of the model's nodeids? The     *)
(* method is Trace.tla's (formal/README.md, "Trace validation"): one step *)
(* per event, the model step the event stands for, constrained by what    *)
(* the event observed; the trace is valid iff some behavior matches every *)
(* event, and then TLC's search depth is the number of events plus one.   *)
(*                                                                         *)
(* A trace is one nodeid's: the recorder (dcfs/testonly/trace_recorder.cc, *)
(* made with `lifetimes`) begins it at the entry reply dcfs counts first,  *)
(* or at the CREATE or TMPFILE that made it, and writes a line for each    *)
(* step of LifetimeChanged and for DESTROY and the starts. Each line       *)
(* carries what dcfs keeps for the nodeid after the step ("st"), which the *)
(* model's state must equal: its lookup count, removed record, written_    *)
(* entry and open files, and its row and the row's nlink (the run's lines: *)
(* only the row). A line that hands the nodeid out has the generation too, *)
(* which tells an object from another that got its inode number ("gen").    *)
(*                                                                         *)
(* The steps are lifetime.tla's per-nodeid operators (AfterLookup, ...),   *)
(* the same ones its actions apply, so a Bug* constant changes both. What  *)
(* a trace leaves free: whether the object still has a name on the backing *)
(* filesystem (`named`: set by a create, a link or a tmpfile, chosen at a  *)
(* removal, and otherwise unchanged, under exclusive access), the held     *)
(* descriptor's cap (a release's heldOk), and the other nodeids and the    *)
(* directory (no event of theirs is mapped here). lifetime.tla's own       *)
(* variables stay at their initial values.                                 *)
(***************************************************************************)
EXTENDS lifetime, Json, IOUtils, Naturals, Sequences, TLC

Log == ndJsonDeserialize(IOEnv.DCFS_TRACE)
Events == SubSeq(Log, 2, Len(Log))
NumEvents == Len(Log) - 1

\* Bounds the trace cannot exceed.
TraceMax == Len(Log) + 1
\* The traced nodeid's object, and an empty directory for lifetime.tla's
\* own (unused) variables.
TraceObjs == {"o"}
TraceBName == [n \in {} |-> None]

Has(e, f) == f \in DOMAIN e

VARIABLES
    nd,     \* the traced nodeid's state (lifetime.tla's IdStates)
    named,  \* its object has a name on the backing filesystem
    cln,    \* the last shutdown was clean (for the start's sweep)
    gen,    \* the generation of the object that the nodeid is ("" if no line
            \* has said it)
    l       \* the next event

E == Events[l]
Ev(name) == l <= NumEvents /\ E.ev = name

\* What the code kept equals the model's, field by field (the run's lines
\* carry only the row).
Matches(k) ==
    /\ Has(k, "lk") => nd'.lk = k.lk
    /\ Has(k, "rec") => nd'.rec = k.rec
    /\ Has(k, "wr") => nd'.wr = k.wr
    /\ Has(k, "refs") => nd'.op = k.refs
    /\ nd'.row = k.row
    /\ nd'.nl0 = k.nl0

StepAny == /\ Matches(E.st)
           /\ gen' = IF Has(E, "gen") THEN E.gen ELSE gen
           /\ l' = l + 1
           /\ UNCHANGED vars

\* Every step but another object's first: a line that says a generation says
\* the object's own.
Step == StepAny /\ (gen = "" \/ gen' = gen)

\* The begin line: no lookup counted, nothing kept, the row as it was.
TraceInit ==
    /\ Init
    /\ LET b == Log[1].st IN
         /\ b.lk = 0 /\ ~b.rec /\ b.wr = "no" /\ b.refs = 0
         /\ nd = [Fresh EXCEPT !.row = b.row, !.nl0 = b.nl0]
    /\ named \in BOOLEAN
    /\ cln \in BOOLEAN
    /\ gen = ""
    /\ l = 1

\* An entry reply: by a name of the object (Lookup: its row found or
\* made), of "." or ".." (no name: the row must exist), or a LINK's (Link:
\* a new name, nlink no longer 0).
\* (A removed record whose object has a name again, a relink whose record
\* failed: the lookup gives the row back, lifetime.tla's Reinstate.)
T_LifeLookup ==
    /\ Ev("lookup") /\ E.via = "lookup" /\ named
    /\ IF nd.rec
       THEN \E w \in RelinkWr(nd) : nd' = AfterLookup(Reinstate(nd, w), "o")
       ELSE nd' = AfterLookup(WithRow(nd, FALSE), "o")
    /\ UNCHANGED <<named, cln>>
    /\ Step
\* A nodeid that is the backing's inode number, looked up by a name of the
\* object that the backing has given the number since: nothing is kept of the
\* one before, and the generation is another. (The same object found again after
\* its row went is no behavior: a row goes only with the last name.)
Another == gen # "" /\ Has(E, "gen") /\ E.gen # gen
T_LifeLookupReused ==
    /\ Ev("lookup") /\ E.via = "lookup" /\ Another
    /\ ~nd.row /\ ~nd.rec /\ nd.lk = 0 /\ nd.op = 0 /\ nd.wr = "no"
    /\ nd' = AfterLookup(WithRow(Fresh, FALSE), "o")
    /\ named' = TRUE
    /\ UNCHANGED cln
    /\ StepAny
T_LifeLookupDot ==
    /\ Ev("lookup") /\ E.via = "dot" /\ nd.row
    /\ nd' = AfterLookup(nd, "o")
    /\ UNCHANGED <<named, cln>>
    /\ Step
T_LifeLink ==
    /\ Ev("lookup") /\ E.via = "link" /\ nd.row
    /\ nd' = AfterLookup([nd EXCEPT !.nl0 = FALSE], "o")
    /\ named' = TRUE
    /\ UNCHANGED cln
    /\ Step
\* A LINK of the removed object (LinkRemoved; lifetime.tla's
\* RelinkRemoved): its row back, or, if its record failed, the removed
\* record kept with the lookup counted. (An EEXIST reply writes no line.)
T_LifeRelink ==
    /\ Ev("lookup") /\ E.via = "link" /\ nd.rec /\ ~nd.row /\ ~named
    /\ nd' \in {AfterLookup(Reinstate(nd, w), "o") : w \in RelinkWr(nd)}
               \cup {AfterLookup(nd, "o")}
    /\ named' = TRUE
    /\ UNCHANGED cln
    /\ Step

\* CREATE and TMPFILE: a new object's first step, whose nodeid may have been
\* another's.
New == gen = "" \/ ~Has(E, "gen") \/ Another
T_LifeCreate ==
    /\ Ev("create") /\ nd = Fresh /\ New
    /\ nd' = AfterOpen(AfterLookup(WithRow(nd, FALSE), "o"), E.w)
    /\ named' = TRUE
    /\ UNCHANGED cln
    /\ StepAny
T_LifeTmpfile ==
    /\ Ev("tmpfile") /\ nd = Fresh /\ New
    /\ nd' = AfterOpen(AfterLookup(WithRow(nd, TRUE), "o"), TRUE)
    /\ named' = FALSE
    /\ UNCHANGED cln
    /\ StepAny

\* OPEN of a nodeid the kernel holds, of its row or its removed record.
T_LifeOpen ==
    /\ Ev("open") /\ nd.k > 0 /\ (nd.row \/ nd.rec)
    /\ nd' = AfterOpen(nd, E.w)
    /\ UNCHANGED <<named, cln>>
    /\ Step

\* RELEASE (the held descriptor's cap left free).
T_LifeRelease ==
    /\ Ev("release") /\ nd.op > 0 /\ MayRelease(nd, E.w)
    /\ \E heldOk \in BOOLEAN : nd' = AfterRelease(nd, E.w, named, heldOk)
    /\ UNCHANGED <<named, cln>>
    /\ Step

\* An unlink's, rmdir's or rename's removal of one of the object's names,
\* both steps (Remove, then Settle): HoldForRemoval held it iff dcfs
\* counted a lookup; whether a name is left is free.
T_LifeRemoved ==
    /\ Ev("removed")
    /\ E.held = (nd.lk > 0)
    /\ \E nm \in BOOLEAN, w \in IF nd.rec THEN RelinkWr(nd) ELSE {"no"} :
         /\ named' = nm
         /\ nd' = AfterSettle(WithRow(nd, FALSE), nm, E.held, w)
    /\ UNCHANGED cln
    /\ Step

\* FORGET, or an entry of a FORGET_MULTI: the kernel must hold the lookups
\* it forgets (a FORGET of more than dcfs counted is no behavior).
T_LifeForget ==
    /\ Ev("forget")
    /\ MayForgetS(nd, E.n)
    /\ nd' = AfterForgetNamed(nd, E.n, IF E.batch THEN Counted(E.n) ELSE E.n,
                              named)
    /\ UNCHANGED <<named, cln>>
    /\ Step

\* DESTROY, a crash, a start after a clean shutdown: the kernel holds
\* nothing, dcfs's memory is gone; the row stays. Whether the shutdown
\* after a DESTROY is clean depends on FinishRun (a writer left makes it
\* unclean), not on this nodeid alone: the next run's crash or restart line
\* says.
T_LifeDestroy ==
    /\ Ev("destroy") /\ nd' = AfterDestroy(nd, named) /\ cln' \in BOOLEAN
    /\ UNCHANGED named
    /\ Step
\* A crash may cut a removal (or a link) after its syscall and before the
\* event that reports it: whether the object has a name is free again.
T_LifeCrash ==
    /\ Ev("crash") /\ nd' = AfterReset(nd) /\ cln' = FALSE
    /\ named' \in BOOLEAN
    /\ Step
T_LifeRestart ==
    /\ Ev("restart") /\ nd.k = 0 /\ nd' = AfterReset(nd) /\ cln' = TRUE
    /\ UNCHANGED named
    /\ Step

\* The start ran (StartRun): its sweep of unnamed rows, at every start.
T_LifeStart ==
    /\ Ev("start")
    /\ nd' = IF BugNoUnnamedSweep \/ (cln /\ BugSweepOnlyUnclean)
             THEN nd ELSE AfterSweep(nd, named)
    /\ UNCHANGED <<named, cln>>
    /\ Step

\* A start that recovered (after an unclean shutdown, or after a clean one
\* on another boot or instance of the backing, or with a dead connection
\* alive: the stop makes no sync point, so a clean shutdown may leave the
\* row dirty; lifetime.tla's RestartWith) probed the row by handle
\* (Startup, once the mount fds exist): it went (`gone`) iff it has no name.
\* One that answered ESTALE is not reported.
T_LifeProbe ==
    /\ Ev("probe") /\ nd.row /\ ~BugNoRecoveredProbe
    /\ E.gone = ~named
    /\ nd' = AfterProbe(nd, E.gone)
    /\ UNCHANGED <<named, cln>>
    /\ Step

TraceNext ==
    \/ T_LifeLookup \/ T_LifeLookupReused \/ T_LifeLookupDot \/ T_LifeLink \/ T_LifeRelink
    \/ T_LifeCreate
    \/ T_LifeTmpfile \/ T_LifeOpen \/ T_LifeRelease \/ T_LifeRemoved
    \/ T_LifeForget \/ T_LifeDestroy \/ T_LifeCrash \/ T_LifeRestart
    \/ T_LifeStart \/ T_LifeProbe
=============================================================================
