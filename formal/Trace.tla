\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------- MODULE Trace --------------------------------
(***************************************************************************)
(* Trace validation: is a recorded run of dcfs a behavior of the model?    *)
(*                                                                         *)
(* The method of Cirstea, Kuppe and Merz ("Validating traces of           *)
(* distributed programs against TLA+ specifications", 2024): the trace is *)
(* a sequence of events recorded by the code (dcfs/testonly/              *)
(* trace_recorder.cc), and this spec takes one step per event, each step  *)
(* the model action (or, for a few events, the short sequence of model    *)
(* actions) that the event stands for, constrained by what the event      *)
(* observed. Every event also carries the directory's cached state after  *)
(* it, which the model's must equal: an action that matches but leaves    *)
(* the cache differently is no match. TLC explores every behavior that    *)
(* matches the events so far; the trace is valid iff some behavior        *)
(* matches all of them. The depth TLC reports then is the number of       *)
(* events plus one; otherwise it is the index of the first event no       *)
(* behavior can explain (tools/trace_validate_main.cc reports it).            *)
(*                                                                         *)
(* One trace is one directory's projection of a run (formal/README.md,    *)
(* "Trace validation", explains the projection and why it is sound). It   *)
(* is read from the newline-delimited JSON file $DCFS_TRACE: the first    *)
(* line is the directory's state when its trace begins, every other line  *)
(* one event. $DCFS_TRACE_LOCK says whether the run kept the kernel's     *)
(* directory lock (KernelDirLock): a guest run does, the forged-request   *)
(* harness, which runs requests inside other requests' syscalls, does not.*)
(***************************************************************************)
EXTENDS dcfs, Json, IOUtils, Naturals, Sequences, FiniteSets, TLC

-----------------------------------------------------------------------------
(* The trace *)

Log == ndJsonDeserialize(IOEnv.DCFS_TRACE)
Header == Log[1]
Events == SubSeq(Log, 2, Len(Log))
NumEvents == Len(Log) - 1

Has(e, f) == f \in DOMAIN e

\* An event's cached state: the value of name x in it ("none": no row).
ObsVal(db, x) ==
    LET is == {i \in DOMAIN db.dent : db.dent[i][1] = x}
    IN IF is = {} THEN "none" ELSE db.dent[CHOOSE i \in is : TRUE][2]
IsKey(v) == v \notin {"none", "unknown", "absent", "listed", "refused"}

TraceRequests == AllKinds \cup MoreKinds

\* Every name the trace mentions (the model's Names).
EvNames(e) ==
    (IF Has(e, "n") THEN {e.n} ELSE {})
    \cup (IF Has(e, "db") THEN {e.db.dent[i][1] : i \in DOMAIN e.db.dent}
          ELSE {})
    \cup (IF Has(e, "listing")
          THEN {e.listing[i][1] : i \in DOMAIN e.listing} ELSE {})
    \cup (IF Has(e, "req") THEN {e.req.n, e.req.m} \ {""} ELSE {})
    \cup (IF Has(e, "names") THEN {e.names[i] : i \in DOMAIN e.names}
          ELSE {})
AllNames == UNION {EvNames(Log[i]) : i \in DOMAIN Log}
\* (The model needs a name; a directory whose trace has none gets one that
\* nothing ever does anything to.)
TraceNames == IF AllNames = {} THEN {"~"} ELSE AllNames

\* The request slots the trace uses, and p0, which it never does: the one a
\* whole getattr (GetattrWhole) runs in.
SlotOf(e) == IF Has(e, "p") THEN {e.p} ELSE {}
TraceProcs == {"p0"} \cup UNION {SlotOf(Events[i]) : i \in DOMAIN Events}
                     \cup (IF Has(Header, "sync_p") THEN {Header.sync_p} ELSE {})

\* Upper bounds the trace cannot exceed (the model's MaxMutations,
\* MaxCrashes).
TraceBound == Len(Log)

TraceLock == IOEnv.DCFS_TRACE_LOCK = "true"

\* The code's renames: flags 0, RENAME_NOREPLACE and RENAME_EXCHANGE (the
\* recorder cuts RENAME_WHITEOUT, which the model has since F321), and a
\* renameat2 that may fail with an errno the model does not tell apart.
TraceRenameFlags == {"none", "noreplace", "exchange"}
TraceRenameCanRefuse == TRUE

\* An order of the names, for the model's InitObj (overriding NameOrder, a
\* CHOOSE over all functions, which TLC cannot evaluate for many names).
RECURSIVE OrderOf(_)
OrderOf(S) == IF S = {} THEN <<>>
              ELSE LET x == CHOOSE y \in S : TRUE IN <<x>> \o OrderOf(S \ {x})
TraceNameOrder == OrderOf(Names)

\* The empty string is no name ("_" in the model).
NameOrNone(s) == IF s = "" THEN None ELSE s

-----------------------------------------------------------------------------
(* The state of the trace: the next event, and which backing object each   *)
(* model object is (the code names objects by inode number and birth time; *)
(* the model by identity). The map is a function from model objects to     *)
(* keys, not necessarily injective: two names hard-linked to one object    *)
(* (which the model does not have) are two model objects with one key. It *)
(* is forgotten at every restart: the code's view of identity across a     *)
(* crash is the backing filesystem's, which a test may have rearranged     *)
(* while dcfs was down (formal/README.md).                                 *)

VARIABLES l, okey

traceVars == <<l, okey>>

\* What an event observed about model objects: pairs <<object, key>>.
DbPairs(db) == {<<dbCur'.dent[x], ObsVal(db, x)>> :
                    x \in {y \in Names : IsKey(ObsVal(db, y))}}

\* Consistent with the map so far (`base`), and with itself; extends it.
Observe(base, pairs) ==
    /\ \A pr \in pairs : pr[1] \in DOMAIN base => base[pr[1]] = pr[2]
    /\ \A pr, pr2 \in pairs : pr[1] = pr2[1] => pr[2] = pr2[2]
    /\ okey' = [o \in DOMAIN base \cup {pr[1] : pr \in pairs} |->
                  IF o \in DOMAIN base THEN base[o]
                  ELSE (CHOOSE pr \in pairs : pr[1] = o)[2]]

\* The model's state after the step agrees with the cached state the event
\* recorded.
DbMatches(db) ==
    /\ dbCur'.complete = db.complete
    /\ dbCur'.epoch = db.epoch
    /\ dbCur'.attrValid = db.valid
    /\ dbCur'.dirty = db.dirty
    /\ dbCur'.clean = db.clean
    /\ durableD' = db.durable
    /\ inflight' = db.inflight
    /\ \A x \in Names :
         LET v == ObsVal(db, x) IN
         CASE v = "none"    -> dbCur'.dent[x] = NoRow
           [] v = "unknown" -> dbCur'.dent[x] = Unknown
           [] v = "absent"  -> dbCur'.dent[x] = Absent
           [] v = "listed"  -> dbCur'.dent[x] = Listed
           [] OTHER         -> dbCur'.dent[x] \in Objs

\* A step for event e: the model's step (`step`, already conjoined by the
\* caller) and these: the cached state, and the objects observed.
Matches(e, extra) ==
    /\ DbMatches(e.db)
    /\ Observe(okey, DbPairs(e.db) \cup extra)
    /\ l' = l + 1

\* What a probe read, as a model object (the slot's rdObj after the step).
ProbePairs(e, o) == IF e.what = "absent" THEN {} ELSE {<<o, e.what>>}
ProbeOK(e, o) == (e.what = "absent") = (o = NoObj)

Stutter == UNCHANGED vars

-----------------------------------------------------------------------------
(* The initial state: the model's Init, except that the directory's cached *)
(* state is the one its trace begins with (a directory's trace begins when *)
(* the cache first has it; the model's Init is the empty cache), assumed  *)
(* correct and durable, and that names whose backing state the trace       *)
(* observes before anything changes them start in that state (fewer       *)
(* initial states to explore; it removes behaviors, so it cannot make an  *)
(* invalid trace valid).                                                   *)

HDB == Header.db

\* Whether the listing at event i read D's names to their end: then its commit
\* completed D.
ReadsToTheEnd(i) ==
    LET is == {j \in DOMAIN Events :
                 j > i /\ Events[j].ev = "populate_commit" /\ Events[j].p = Events[i].p}
    IN /\ is # {}
       /\ Events[CHOOSE j \in is : \A k \in is : j <= k].db.complete
\* The first event that observes name x on the backing filesystem: a probe
\* of it, or a listing that has it or that read to the end (which observes every
\* name). 0 if none.
Observes(i, x) ==
    LET e == Events[i] IN
    \/ e.ev = "probe" /\ e.n = x
    \/ /\ e.ev = "populate_read"
       /\ (\E k \in DOMAIN e.listing : e.listing[k][1] = x) \/ ReadsToTheEnd(i)
FirstObs(x) == LET is == {i \in DOMAIN Events : Observes(i, x)}
               IN IF is = {} THEN 0
                  ELSE CHOOSE i \in is : \A j \in is : i <= j
\* Whether a syscall that may have changed x comes before event i.
ChangedBefore(x, i) ==
    \E j \in 1..(i - 1) : /\ Events[j].ev = "syscall"
                          /\ x \in {Events[j].names[k] :
                                      k \in DOMAIN Events[j].names}
ObservedPresent(x, i) ==
    LET e == Events[i] IN
    IF e.ev = "probe" THEN e.what # "absent"
    ELSE \E k \in DOMAIN e.listing : e.listing[k][1] = x
Determined == {x \in Names : FirstObs(x) # 0 /\ ~ChangedBefore(x, FirstObs(x))}
DetPresent == {x \in Determined : ObservedPresent(x, FirstObs(x))}

\* How the directory's row came to be (the begin line's "origin"): created by
\* a mkdir (its backing directory is empty, its cached state has no
\* entries and its dirty row from the create's phase 3), first seen in its
\* parent's listing or by ParentOf (a new directories row: no entries, an
\* incomplete listing, epoch 0), or already there when the trace began
\* ("existing": the assumption that it was correct).
\*
\* Born dirty (step 23.11): a row a listing or resolve inserts is dirty iff
\* its parent has a mutation's mark (the model's FillMarks, which the begin
\* line's "parent_marked" reports from the parent's row), both ways: a
\* clean row under a marked parent is formal/known_bugs/
\* borndirty_fill_unmarked, and a dirty one under a clean parent is a
\* mark the model does not make. A row ParentOf inserts is always dirty
\* (ParentOf: its rule cannot see the grandparent's mark).
Origin == IF Has(Header, "origin") THEN Header.origin ELSE "existing"
OriginOK ==
    CASE Origin = "mkdir" ->
           /\ HDB.dent = <<>> /\ HDB.dirty /\ HDB.epoch = 0
      [] Origin = "listing" ->
           /\ HDB.dent = <<>> /\ ~HDB.complete /\ HDB.epoch = 0
           /\ Has(Header, "parent_marked")
           /\ HDB.dirty = Header.parent_marked
      [] Origin = "parent" ->
           /\ HDB.dent = <<>> /\ ~HDB.complete /\ HDB.epoch = 0
           /\ HDB.dirty
      [] Origin = "existing" -> TRUE
      [] OTHER -> FALSE

InSync == Has(Header, "sync_p")

TraceInit ==
    /\ l = 1
    /\ HDB.inflight = 0
    /\ OriginOK
    /\ \E free \in SUBSET (Names \ Determined) :
         LET present == DetPresent \cup free IN
         /\ Origin = "mkdir" => present = {}
         /\ \A x \in Names :
              LET v == ObsVal(HDB, x) IN
              /\ IsKey(v) \/ v = "listed" => x \in present
              /\ v = "absent" => x \notin present
              /\ (v = "none" /\ HDB.complete) => x \notin present
         /\ bCur = [names |-> [x \in Names |-> IF x \in present
                                                THEN InitObj(x) ELSE NoObj],
                    ver |-> 0, ever |-> 0, f |-> 0, fs |-> 0,
                    fn |-> FInitExists, fw |-> 0, fc |-> FALSE,
                    data |-> InitData]
    /\ bSeq = <<bCur>>
    \* (`carriedD`: whether this run carries D's row from an orderly stop,
    \* which the log does not say: either, and the lines of a later start
    \* tell which. Only a start reads it.)
    /\ \E carriedD \in IF HDB.dirty THEN {{}, {"D"}} ELSE {{}} :
       dbCur = [dent |-> [x \in Names |->
                            LET v == ObsVal(HDB, x) IN
                            CASE v = "none" -> NoRow
                              [] v = "unknown" -> Unknown
                              [] v = "absent" -> Absent
                              [] v = "listed" -> Listed
                              [] OTHER -> InitObj(x)],
                complete |-> HDB.complete, epoch |-> HDB.epoch,
                attrValid |-> HDB.valid, attr |-> 0, attrBad |-> FALSE,
                dirty |-> HDB.dirty,
                clean |-> HDB.clean,
                \* The file F of the model (steps 23.8, 23.11) is no
                \* directory's: it exists, with a row nothing is known of,
                \* and no traced request reaches it.
                fRow |-> FInitExists, fDent |-> "unknown",
                fValid |-> FALSE, fAttr |-> 0, fattrBad |-> FALSE,
                fDirty |-> "no",
                fWritten |-> FALSE, fCap |-> "unknown",
                fHeldMark |-> FALSE, fKnown |-> {}, fWHold |-> FALSE,
                \* No directory E either (P6-S7: ENames = {}).
                eattrValid |-> FALSE, eattr |-> 0, eattrBad |-> FALSE,
                edirty |-> FALSE,
                carried |-> carriedD, later |-> FALSE]
    /\ dbOpts = {dbCur}
    /\ okey = [o \in {InitObj(x) : x \in {y \in Names : IsKey(ObsVal(HDB, y))}}
                 |-> ObsVal(HDB, CHOOSE x \in Names : InitObj(x) = o)]
    \* A daemon's recorder begins the traces when StartRun has committed,
    \* before Startup's probe ends (ProbesDone): "probe" then.
    /\ mode \in {"up", "probe"}
    \* A row that appears while a sync point is past its snapshot (a mkdir
    \* during its syncfs; the begin line's "sync_p", step 23.11): that sync
    \* point is in flight at S2, and its snapshot predates the row (the
    \* clock moved since: seq 1, snap 0), so its clear keeps the row's mark
    \* and empties Context::dirty.durable.
    /\ seq = (IF InSync THEN 1 ELSE 0)
    /\ inflight = 0 /\ eseq = 0 /\ durableD = HDB.durable /\ running = None
    /\ ge = NoE
    /\ ps = [p \in Procs |->
               IF InSync /\ p = Header.sync_p
               THEN [NewReq("sync", None, None, "S2", None, None, FALSE)
                       EXCEPT !.steps = {"syncfs"}]
               ELSE IdleProc]
    /\ servedWrong = FALSE
    /\ fm = NoF
    /\ stamp = NumNames + 1 /\ muts = 0 /\ crashes = 0
    /\ bStop = NoStop

-----------------------------------------------------------------------------
(* Steps that are more than one model action, or a model action restricted *)
(* to one of its cases. Each is a sequence of model steps with nothing in   *)
(* between, which the model allows (it allows every interleaving).        *)

\* A request of kind k (names n, m; a rename's flag fl) arrives: the
\* matching case of Arrive. (Arrive itself is a disjunction over kinds,
\* names and flags; an event says which.) The last conjunct checks the step
\* is one of Arrive's.
ArriveAs(p, k, n, m, fl) ==
    /\ ps[p].pc = "idle" /\ mode = "up" /\ running = None
    /\ k \in Requests
    /\ CASE k = "lookup" ->
              /\ LockFree(KernelDirLock)
              /\ LKFrom(p, NewReq("lookup", n, None, "LK", n, "Reply",
                                  KernelDirLock))
              /\ UNCHANGED muts
         [] k \in Listings ->
              /\ LockFree(KernelDirLock)
              /\ RDFrom(p, NewReq(k, None, None, "RD", None, None,
                                  KernelDirLock))
              /\ UNCHANGED muts
         [] k = "getattr" ->
              /\ GAFrom(p, NewReq("getattr", None, None, None, None, None,
                                  FALSE))
              /\ UNCHANGED muts
         [] k \in {"create", "linkcreate"} ->
              /\ LockFree(KernelDirLock)
              /\ muts < MaxMutations /\ muts' = muts + 1
              /\ C1From(p, NewReq(k, n, None, "C1", None, None,
                                  KernelDirLock))
         [] k = "unlink" ->
              /\ LockFree(KernelDirLock)
              /\ muts < MaxMutations /\ muts' = muts + 1
              /\ LKFrom(p, [NewReq("unlink", n, None, "LK", n, "U1",
                                   KernelDirLock)
                               EXCEPT !.rsnap = ResolveSnapshot])
         [] k = "rename" ->
              /\ LockFree(KernelDirLock)
              /\ muts < MaxMutations /\ muts' = muts + 1
              /\ n # m
              /\ LKFrom(p, [NewReq("rename", n, m, "LK", n, "R0",
                                   KernelDirLock)
                               EXCEPT !.rsnap = ResolveSnapshot, !.fl = fl])
         [] k = "attrchange" ->
              /\ LockFree(KernelDirLock)
              /\ muts < MaxMutations /\ muts' = muts + 1
              /\ A1From(p, NewReq("attrchange", None, None, "A1", None, None,
                                  KernelDirLock))
         [] k = "sync" ->
              /\ S1From(p, NewReq("sync", None, None, "S1", None, None, FALSE))
              /\ UNCHANGED muts
    /\ UNCHANGED <<mode, crashes, bStop>>
    /\ Arrive(p)

\* A whole getattr of the directory, with nothing in between: Arrive
\* (GAFrom with the attributes unknown: the snapshot), GetattrStat and
\* GetattrFill. Its snapshot is taken in the same step as the fill, so
\* CanFill is "no mutation in flight". For the code's fills of a
\* directory's attributes that are not a getattr's own: a parent's listing
\* recording its child rows (PopulateDirectory, ResolveName), ParentOf,
\* and InitRoot at startup.
GetattrWhole ==
    /\ mode \in {"up", "probe"} /\ running = None /\ "getattr" \in Requests
    /\ \E p \in Procs : ps[p].pc = "idle"
    /\ ~dbCur.attrValid
    /\ IF inflight = 0
       THEN Commit([dbCur EXCEPT !.attrValid = TRUE, !.attr = bCur.ver], FALSE)
       ELSE UnchangedDB
    /\ UNCHANGED <<bCur, bSeq, mode, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

-----------------------------------------------------------------------------
(* One action per kind of event (and model action it can be), named T_<the *)
(* model action>, so that TLC's coverage report (-coverage) says which      *)
(* model actions the trace took. e is the next event, p its slot.          *)

E == Events[l]
P == E.p
\* The next event is of kind `name` (and there is one).
Ev(name) == l <= NumEvents /\ E.ev = name
\* (The recorder leaves a rename's flag out when it is 0: "none".)
Req(e) == [k |-> e.req.k, n |-> NameOrNone(e.req.n), m |-> NameOrNone(e.req.m),
           fl |-> IF "fl" \in DOMAIN e.req THEN e.req.fl ELSE "none"]

\* LookupOrPopulate's cache read: what the event says it decided.
LookupOutcome(e, p) ==
    LET v == dbCur.dent[e.n] IN
    CASE e.out = "found"    -> v \in Objs
      [] e.out = "neg"      -> v = Absent \/ (v = NoRow /\ dbCur.complete)
      [] e.out = "resolve"  -> ps'[p].pc = "RN_probe"
LookupPairs(e) ==
    IF e.out = "found" THEN {<<dbCur.dent[e.n], e.key>>} ELSE {}

T_ArriveLookup ==
    /\ Ev("lookup") /\ ps[P].pc = "idle"
    /\ E.req.k \in {"lookup", "unlink", "rename"}
    /\ E.n = E.req.n
    /\ ArriveAs(P, Req(E).k, Req(E).n, Req(E).m, Req(E).fl)
    /\ LookupOutcome(E, P)
    /\ Matches(E, LookupPairs(E))

T_LookupStep ==
    /\ Ev("lookup") /\ ps[P].pc = "LK" /\ ps[P].lk = E.n
    /\ LookupStep(P)
    /\ LookupOutcome(E, P)
    /\ Matches(E, LookupPairs(E))

T_ResolveProbe ==
    /\ Ev("probe") /\ ps[P].pc = "RN_probe" /\ ps[P].lk = E.n
    /\ ResolveProbe(P)
    /\ ProbeOK(E, ps'[P].rdObj)
    /\ Matches(E, ProbePairs(E, ps'[P].rdObj))

T_ResolveCommit ==
    /\ Ev("resolve_commit")
    /\ E.recorded = CanFill(ps[P].snap)
    /\ ResolveCommit(P)
    /\ Matches(E, {})

T_PopulateRead ==
    /\ Ev("populate_read")
    /\ PopulateRead(P)
    /\ LET listed == {E.listing[k][1] : k \in DOMAIN E.listing}
           keyOf(x) == E.listing[CHOOSE k \in DOMAIN E.listing :
                                    E.listing[k][1] = x][2]
           \* (A name not probed is there; which object it is nobody saw.)
           probed == {x \in listed : keyOf(x) # "unprobed"}
       \* (A part of the names, perhaps, and none that changed since it was
       \* read: which it had the commit says.)
       IN /\ listed \subseteq NamesRead(ps'[P])
          /\ Matches(E, {<<ps'[P].rdList[x], keyOf(x)>> : x \in probed})

T_PopulateCommit ==
    /\ Ev("populate_commit")
    /\ E.recorded = FillRecords(ps[P])
    /\ PopulateCommit(P)
    /\ Matches(E, {})

\* A listing's arrival. A recovering start's re-read of a listing
\* (dcfs/backing.cc, RereadRecovered; ProtocolEvents::RereadBegin) is one
\* too, a "readdirmore", as it probes each name: it comes after ProbesDone
\* (mode "up") and before any request, and takes a listing's steps (list check,
\* population, list check, a reply with its status), so the recorder writes a
\* listing's lines for it and no model action is added; its attribute refreshes
\* are getattrs.
\* A list_check line says whether the listing was taken from the cache then
\* (up to its first unknown name); a list_resolve line, that the unknown name
\* E.n is resolved next.
\* (So too a listing of the parts read so far: D is not complete then, but the
\* code has a reading that waits, `waits`.)
ListOutcome(e, p) ==
    IF e.ev = "list_resolve"
    THEN ps'[p].pc = "RN_probe" /\ ps'[p].lk = e.n
    ELSE /\ ps'[p].pc # "RN_probe"
         /\ e.complete = (/\ ps'[p].pc # "PD_read"
                          /\ ~(ps'[p].pc = "idle" /\ ps'[p].rep.e = "EAGAIN"))
         /\ e.complete => dbCur.complete \/ (Has(e, "waits") /\ e.waits)
T_ArriveReaddir ==
    /\ Ev("list_check") \/ Ev("list_resolve")
    /\ ps[P].pc = "idle"
    /\ E.req.k \in Listings
    /\ ArriveAs(P, E.req.k, None, None, "none")
    /\ ListOutcome(E, P)
    /\ Matches(E, {})

T_ReaddirStep ==
    /\ Ev("list_check") \/ Ev("list_resolve")
    /\ ReaddirStep(P)
    /\ ListOutcome(E, P)
    /\ Matches(E, {})

\* Readdirplus's check of "."'s attributes, part of its RDFrom step: it
\* found them valid (the request is done) or not (its statx is next).
T_ReaddirplusAttrCheck ==
    /\ Ev("rdp_attr_check")
    /\ IF E.valid THEN ps[P].pc = "idle" ELSE ps[P].pc = "RDP_stat"
    /\ Stutter
    /\ Matches(E, {})

T_ArriveGetattr ==
    /\ Ev("attr_check") /\ ps[P].pc = "idle"
    /\ E.valid = dbCur.attrValid
    /\ ArriveAs(P, "getattr", None, None, "none")
    /\ Matches(E, {})

\* The event says whether the statx reported a time that is no time (`bad`):
\* the model's choice (rdBad) is the code's. A kept log from before the field
\* has no `bad`: none of its statx had a bad time.
StatBad == ps'[P].rdBad = (IF Has(E, "bad") THEN E.bad ELSE FALSE)
T_ReaddirplusStat ==
    Ev("stat") /\ ReaddirplusStat(P) /\ StatBad /\ Matches(E, {})
T_GetattrStat == Ev("stat") /\ GetattrStat(P) /\ StatBad /\ Matches(E, {})
\* A mutation's statx of the directory in its phase 3, with the mutation in
\* flight (row F1513).
T_CreateStat == Ev("stat") /\ CreateDirStat(P) /\ StatBad /\ Matches(E, {})
T_UnlinkStat == Ev("stat") /\ UnlinkDirStat(P) /\ StatBad /\ Matches(E, {})
T_RenameStat == Ev("stat") /\ RenameDirStat(P) /\ StatBad /\ Matches(E, {})
T_AttrChangeStat ==
    Ev("stat") /\ AttrChangeDirStat(P) /\ StatBad /\ Matches(E, {})

FillOK == Ev("fill") /\ E.recorded = (CanFill(ps[P].snap) /\ ~ps[P].rdBad)
T_ReaddirplusFill == FillOK /\ ReaddirplusFill(P) /\ Matches(E, {})
T_GetattrFill     == FillOK /\ GetattrFill(P)     /\ Matches(E, {})

\* A fill of the directory's attributes outside its own requests (see
\* GetattrWhole); `filled` is the code's own decision. Valid attributes
\* stay valid (the model does not see the value: refreshing a correct value
\* changes nothing; the recorder makes a fill that records against the
\* guard's rule an "unexplained" line); a fill that did not record leaves
\* unknown ones unknown, and a statx time that is no time (a fill that did
\* not record for that, which the guard never refuses) also takes valid ones
\* to unknown: the row keeps its identity and handle and nothing of the
\* statx (UpdateAttr; always correct, as unknown attributes are).
GetattrWholeUnknown ==
    /\ dbCur.attrValid
    /\ Commit([dbCur EXCEPT !.attrValid = FALSE, !.attr = 0], FALSE)
    /\ UNCHANGED <<bCur, bSeq, mode, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>
T_GetattrWhole ==
    /\ Ev("child_fill")
    /\ IF E.filled
       THEN IF dbCur.attrValid THEN Stutter ELSE GetattrWhole
       ELSE IF dbCur.attrValid THEN GetattrWholeUnknown ELSE Stutter
    /\ Matches(E, {})

\* Phase 1. The code commits with a WAL fsync unless every inode it names
\* is durably dirty; the model unless the directory is (it leaves the other
\* inodes out), so where the model takes the fast path the code may still
\* fsync, which leaves fewer crash outcomes than the model allows.
SyncedOK == ~durableD => E.synced

T_ArriveCreate ==
    /\ Ev("phase1") /\ E.outcome = "begun" /\ ps[P].pc = "idle"
    /\ E.req.k \in {"create", "linkcreate"}
    /\ SyncedOK
    /\ ArriveAs(P, E.req.k, Req(E).n, None, "none")
    /\ Matches(E, {})

\* An attribute change of D (step 12.11): its phase 1 is its Arrive.
T_ArriveAttrChange ==
    /\ Ev("phase1") /\ E.outcome = "begun" /\ ps[P].pc = "idle"
    /\ E.req.k = "attrchange"
    /\ SyncedOK
    /\ ArriveAs(P, "attrchange", None, None, "none")
    /\ Matches(E, {})

T_UnlinkPhase1 ==
    /\ Ev("phase1")
    /\ ps[P].pc = "U1" /\ ps[P].res.k # "neg"
    /\ (E.outcome = "begun") => SyncedOK
    /\ UnlinkPhase1(P)
    /\ (E.outcome = "begun") = (ps'[P].pc = "U_sys")
    /\ Matches(E, {})

T_RenamePhase1 ==
    /\ Ev("phase1")
    /\ ps[P].pc = "R1"
    /\ (E.outcome = "begun") => SyncedOK
    /\ RenamePhase1(P)
    /\ (E.outcome = "begun") = (ps'[P].pc = "R_sys")
    /\ Matches(E, {})

\* The unlink's resolve found nothing: its phase-1 step replies ENOENT.
T_UnlinkPhase1Absent ==
    /\ Ev("resolved") /\ ~E.found /\ ps[P].res.k = "neg"
    /\ UnlinkPhase1(P)
    /\ Matches(E, {})

\* ... or found the name: its phase-1 step (phase1 event) is next.
T_UnlinkResolved ==
    /\ Ev("resolved") /\ E.found
    /\ ps[P].pc = "U1" /\ ps[P].res.k = "found" /\ ps[P].n = E.n
    /\ Stutter
    /\ Matches(E, {})

T_RenameResolveDst ==
    /\ Ev("resolved") /\ ps[P].n = E.n
    /\ E.found = (ps[P].res.k # "neg")
    /\ RenameResolveDst(P)
    /\ Matches(E, {})

SyscallOK(okpc) == E.errno = 0 <=> ps'[P].pc = okpc
\* (A linkcreate has no probe: its statx of D is next.)
T_CreateSyscall ==
    /\ Ev("syscall") /\ CreateSyscall(P)
    /\ SyscallOK(IF ps[P].kind = "linkcreate" THEN "C_dstat" ELSE "C_probe")
    /\ Matches(E, {})
T_UnlinkSyscall ==
    /\ Ev("syscall") /\ UnlinkSyscall(P) /\ SyscallOK("U_dstat")
    /\ Matches(E, {})
\* renameat2's errno as the model's outcome (RSys): ENOENT, EEXIST for a
\* RENAME_NOREPLACE (without it, EEXIST is rename(2)'s "a non-empty
\* directory"), and any other errno the refusal "EREFUSED".
RenameEff(n, fl) ==
    CASE n = 0 -> "ok" [] n = 2 -> "ENOENT"
      [] n = 17 /\ fl = "noreplace" -> "EEXIST"
      [] OTHER -> "EREFUSED"
T_RenameSyscall ==
    /\ Ev("syscall") /\ RenameSyscall(P) /\ SyscallOK("R_dstat")
    /\ ps'[P].eff = RenameEff(E.errno, ps[P].fl)
    /\ Matches(E, {})

\* (The model's attribute change never fails: its syscall line's errno is
\* 0, a failed one being cut by the recorder.)
T_AttrChangeSyscall ==
    /\ Ev("syscall") /\ AttrChangeSyscall(P) /\ E.errno = 0
    /\ Matches(E, {})

T_CreateProbe ==
    /\ Ev("probe") /\ ps[P].pc = "C_probe" /\ ps[P].n = E.n
    /\ CreateProbe(P)
    /\ ProbeOK(E, ps'[P].rdObj)
    /\ Matches(E, ProbePairs(E, ps'[P].rdObj))

\* The end of a mutation: its phase 3 (with what Mutation::Owns said) or
\* its failure.
OwnedOK == E.owned = Owns(ps[P])
T_CreatePhase3 ==
    /\ Ev("end") /\ (ps[P].rdObj # NoObj => OwnedOK)
    /\ ~Has(E, "unrecorded")
    /\ CreatePhase3(P) /\ Matches(E, {})
\* A linkcreate of a removed object that could not record it (row F3291):
\* CreatePhase3Failed's effect (dcfs.tla, CRecFailed), also before D's statx,
\* as the object's own, which the model lacks, comes first and may fail. Only
\* if the line says that the object got no row back ("unrecorded").
T_LinkcreateUnrecorded ==
    /\ Ev("end") /\ Has(E, "unrecorded") /\ ps[P].kind = "linkcreate"
    /\ At(P, "C_dstat") \/ At(P, "C_rec")
    /\ EndMutation(TRUE)
    /\ Reply(P, ps[P], Rep(CRecFailedReply(ps[P]), {}))
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>> /\ F
    /\ Matches(E, {})
T_UnlinkPhase3 ==
    /\ Ev("end") /\ OwnedOK /\ UnlinkPhase3(P) /\ Matches(E, {})
T_RenamePhase3 ==
    /\ Ev("end") /\ OwnedOK /\ RenamePhase3(P) /\ Matches(E, {})
\* The end of an attribute change: its phase 3 records D's attributes if
\* Mutation::Owns says so (row F1513), then its Mutation::End.
T_AttrChangePhase3 ==
    Ev("end") /\ OwnedOK /\ AttrChangePhase3(P) /\ Matches(E, {})
T_CreateFailed == Ev("end") /\ CreateFailed(P) /\ Matches(E, {})
T_UnlinkFailed == Ev("end") /\ UnlinkFailed(P) /\ Matches(E, {})
T_RenameFailed == Ev("end") /\ RenameFailed(P) /\ Matches(E, {})

\* A failed mutation re-resolves its names: a rename's second name is
\* RenameFailed2; every other re-resolve is its LookupStep (next event).
T_RenameFailed2 ==
    /\ Ev("reresolve") /\ ps[P].pc = "R_fail2" /\ ps[P].m = E.n
    /\ RenameFailed2(P) /\ Matches(E, {})
T_Reresolve ==
    /\ Ev("reresolve") /\ ps[P].pc = "LK" /\ ps[P].lk = E.n
    /\ Stutter /\ Matches(E, {})

\* A point of one object (row F3061): the line's "object" says which, only
\* ever the traced directory itself, whose fsync the "fsync" line answers. A
\* point whose line has none is a whole one, a syncfs. (Trace.cfg:
\* SyncArm <- TraceSyncArm, PointSteps <- TracePointSteps.)
TraceSyncArm == "each"
TracePointSteps(kind) ==
    IF kind = "sync" /\ Has(E, "object") THEN {{"fsyncD"}} ELSE {{"syncfs"}}
T_FsyncObject ==
    /\ Ev("fsync") /\ ps[P].pc = "S2" /\ ps[P].steps = {"fsyncD"}
    /\ Stutter /\ Matches(E, {})
T_ArriveSync ==
    /\ Ev("sync_begin") /\ ps[P].pc = "idle"
    /\ ArriveAs(P, "sync", None, None, "none")
    /\ Matches(E, {})
\* syncfs returned: no model step (the model's syncfs took effect at S1).
T_Syncfs ==
    /\ Ev("syncfs") /\ ps[P].pc = "S2" /\ ps[P].steps = {"syncfs"} /\ Stutter /\ Matches(E, {})
T_SyncClearDirty ==
    /\ Ev("sync_clear") /\ SyncClearDirty(P) /\ Matches(E, {})
\* The cache's durable point (step 25.28b): the periodic sync point's, or
\* an FSYNC's or FSYNCDIR's (requests the traces do not show).
T_CacheDurable ==
    /\ Ev("cache_durable") /\ MakeCacheDurable /\ Matches(E, {})

\* A request acts on its interrupt (FUSE_INTERRUPT). Only hand-written traces have
\* the line: a listing that ends for one has its list_check line, after the
\* interrupt_arrives line. The interrupt's arrival is that same event
\* (CanArrive, then the act: two model steps with nothing between), unless an
\* interrupt_arrives line came first.
T_Interrupt ==
    /\ Ev("interrupt")
    /\ AtInterruptionPoint(ps[P])
    /\ \/ Interrupt(P)
       \/ CanArrive(P) /\ InterruptFrom(P, ps[P])
    /\ Matches(E, {})

\* Step 22.5: an interruption point of a listing found the request interrupted:
\* from here on, at an interruption point the model allows only Interrupt, so a
\* name that the code probes there instead is rejected at its line.
T_InterruptArrives ==
    Ev("interrupt_arrives") /\ InterruptArrives(P) /\ Matches(E, {})

\* The errno of the request's reply, as the reply line records it (Linux's
\* numbers): the one the FUSE request sent (ProtocolEvents::Replied), 0 for
\* a reply that is not an error; for a frame inside a request (a getattr
\* or lookup of its own), the errno of the status it returned. Any errno
\* not listed here is one the model never replies (the recorder cuts the
\* trace there instead of writing a reply line), but for a rename's
\* refusal ("EREFUSED", ReplyErrnoOK).
ErrnoClass(n) ==
    CASE n = 0 -> "ok" [] n = 2 -> "ENOENT" [] n = 4 -> "EINTR"
      [] n = 11 -> "EAGAIN" [] n = 17 -> "EEXIST" [] OTHER -> "other"
\* The code's reply has the errno class of the model's reply (`rep`, step
\* 12.7b), a rename's refusal any errno but 0 and ENOENT (the recorder
\* checks it is its syscall's) ...
ReplyErrnoOK(n, v) ==
    \/ v.e = ErrnoClass(n)
    \/ v.e = "EREFUSED" /\ n \notin {0, 2}
\* ... and a lookup's reply the same answer: its line carries what
\* LookupOrPopulate answered ("ans": "neg", or the key of the object it
\* found), which must be the model's reply's entry (the object's key is
\* checked against the object map, ReplyPairs).
EntryAnswers(v) == {x \in v.a : x.k \in {"found", "neg"}}
ReplyAnswerOK(e, v) ==
    (v.e = "ok" /\ EntryAnswers(v) # {}) =>
        /\ Has(e, "ans")
        /\ \A x \in EntryAnswers(v) : (x.k = "neg") = (e.ans = "neg")
ReplyPairs(e, v) ==
    IF Has(e, "ans") THEN {<<x.o, e.ans>> : x \in {y \in v.a : y.k = "found"}}
    ELSE {}

\* The request replied; the model's request had already (its last step),
\* with the same errno class and, for a lookup, the same answer.
T_Reply ==
    /\ Ev("reply") /\ ps[P].pc = "idle"
    /\ ReplyErrnoOK(E.errno, ps[P].rep)
    /\ ReplyAnswerOK(E, ps[P].rep)
    /\ Stutter /\ Matches(E, ReplyPairs(E, ps[P].rep))

\* A RENAME_EXCHANGE whose destination's resolve found nothing: its
\* phase-1 step replies ENOENT, with no phase-1 line; the reply's line is
\* that step.
T_RenamePhase1Absent ==
    /\ Ev("reply") /\ ps[P].pc = "R1"
    /\ ps[P].fl = "exchange" /\ ps[P].res.k = "neg"
    /\ RenamePhase1(P)
    /\ ReplyErrnoOK(E.errno, ps'[P].rep)
    /\ Matches(E, {})

T_BeginShutdown == Ev("shutdown") /\ BeginShutdown /\ Matches(E, {})
T_StopCkpt == Ev("checkpoint") /\ StopCkpt /\ Matches(E, {})
T_StopFlag == Ev("clean") /\ StopFlag /\ Matches(E, {})

T_Crash == Ev("crash") /\ Crash /\ Matches(E, {})
\* F1442: a stop of the backing filesystem through dcfs (DirCacheFS::Ioctl
\* forwarded FS_IOC_SHUTDOWN, and the backing filesystem took it), with the
\* caller's flag.
T_BackingStop ==
    /\ Ev("backing_stop") /\ BackingStop(E.flag) /\ Matches(E, {})
\* The crash line of a start after a run that exited without the
\* clean-shutdown flag, the model's daemon being down already. Only after
\* such a run: a crash line after StopFlag recorded the flag is no step of
\* the model's (//formal:trace_crash_after_clean_test).
T_ExitedUnclean ==
    /\ Ev("crash") /\ mode = "down" /\ ~dbCur.clean
    /\ Stutter /\ l' = l + 1
    /\ UNCHANGED okey
\* F1442: the administrator's remount of the stopped backing filesystem and
\* then the start, with nothing between that dcfs sees (it is down).
RemountRestart ==
    /\ mode = "down" /\ Stopped /\ mode' = "recover"
    /\ bCur' = StopState /\ bSeq' = <<StopState>> /\ bStop' = NoStop
    /\ fm' = [fm EXCEPT !.lost = @ \/ FBehind(dbCur, StopState),
                        !.newinst = TRUE]
    /\ UNCHANGED <<dbCur, dbOpts, seq, inflight, eseq, durableD, ge, running,
                   ps, servedWrong, stamp, muts, crashes>>
\* A new process: the object map starts over (see okey).
T_Restart ==
    /\ Ev("restart") /\ (Restart \/ RemountRestart)
    /\ DbMatches(E.db) /\ Observe(<<>>, DbPairs(E.db)) /\ l' = l + 1
\* Recover (which may also forget present dentries: the model's children
\* are not in its dirty set), restricted to what the code's recovery may
\* forget: a present dentry becomes unknown only if the object it points at
\* was dirty (the recover line lists the keys of every inode that was).
\* Row F3022: a directory's trace follows no file, so its F has no hold for
\* the start's late close to end (dcfs_steps.tla, LateClose), which may take
\* the clean flag from D's database. The recover line says what the late
\* closes that read their file found (the recorder compares the rows):
\* "late_close" is "moved" if one found other attributes than the copy its
\* open kept, or had no copy, else "same"; no field, no such close. The
\* step is then the model's own for an F held so: LateCloseCode, with the
\* cache it starts from (dbCur) one whose F has the hold, and the copy
\* CloseClean compares (and no mutation's row, whose close reads nothing).
\* That a clean stop leaves such a hold and the start
\* takes this branch is LateCloseReach.tla's witness. Nothing else about D
\* changes, and the flag must go exactly when the model's does
\* (DbMatches): a flag gone with no late close, or with one that found the
\* file as it was, is refused, and so is one kept by a close that did not
\* (//formal:trace_late_close_*_test). (Trace.cfg: LateClose <-
\* TraceLateClose.) A late close whose read failed has no field: the model
\* has no failing statx there.
WithHold(known) ==
    INSTANCE dcfs WITH dbCur <- [dbCur EXCEPT !.fHeldMark = TRUE,
                                              !.fKnown = known,
                                              !.fDirty = "no"]
TraceLateClose(d) ==
    IF ~(Ev("recover") /\ Has(E, "late_close")) THEN LateCloseCode(d)
    ELSE CASE E.late_close = "same" -> WithHold({bCur.f})!LateCloseCode(d)
           [] E.late_close = "moved" -> WithHold({})!LateCloseCode(d)
\* A start that keeps files for a dead connection (dcfs_steps.tla, DeadOpen)
\* says so on its recover line ("dead_open"): it recovers, whatever the last
\* stop, and its commit takes the clean flag, as the model's own DeadOpenRow
\* does for an F so held. The model's F keeps the mutation's row, and not the
\* hold: the trace does not show the connection's going, which ends it, and a
\* later line may stand for another file.
\* (Trace.cfg: DeadConnectionMayLive, OpenAtCrash and DeadOpenRow <- these.)
TraceDeadOpen == Ev("recover") /\ Has(E, "dead_open")
TraceOpenAtCrash(d) == TraceDeadOpen
TraceDeadOpenRow(r) == [DeadOpenRowCode(r) EXCEPT !.fHeldMark = FALSE]
DirtyKeys(e) == IF Has(e, "dirty_keys")
                THEN {e.dirty_keys[i] : i \in DOMAIN e.dirty_keys} ELSE {}
T_Recover ==
    /\ Ev("recover")
    /\ Recover
    /\ LET rd == RecoverDirty(ToRecover(dbCur)) IN
       \A x \in Names :
         (rd.dent[x] \in Objs /\ dbCur'.dent[x] = Unknown) =>
           (rd.dent[x] \in DOMAIN okey /\ okey[rd.dent[x]] \in DirtyKeys(E))
    /\ Matches(E, {})
T_StartRun == Ev("start_run") /\ StartRun /\ Matches(E, {})
\* Startup's probe ended (the recovered rows stay dirty).
T_ProbesDone == Ev("recovery_done") /\ ProbesDone /\ Matches(E, {})

\* One step per event (each action checks there is a next event, and moves
\* past it).
TraceNext ==
    \/ T_ArriveLookup \/ T_LookupStep \/ T_ResolveProbe \/ T_ResolveCommit
    \/ T_PopulateRead \/ T_PopulateCommit
    \/ T_ArriveReaddir \/ T_ReaddirStep \/ T_ReaddirplusAttrCheck
    \/ T_ArriveGetattr
    \/ T_ReaddirplusStat \/ T_GetattrStat \/ T_CreateStat \/ T_UnlinkStat
    \/ T_RenameStat \/ T_AttrChangeStat
    \/ T_ReaddirplusFill \/ T_GetattrFill
    \/ T_GetattrWhole
    \/ T_ArriveCreate \/ T_UnlinkPhase1 \/ T_RenamePhase1 \/ T_ArriveAttrChange
    \/ T_UnlinkPhase1Absent \/ T_UnlinkResolved \/ T_RenameResolveDst
    \/ T_RenamePhase1Absent
    \/ T_CreateSyscall \/ T_UnlinkSyscall \/ T_RenameSyscall
    \/ T_AttrChangeSyscall
    \/ T_CreateProbe
    \/ T_CreatePhase3 \/ T_LinkcreateUnrecorded
    \/ T_UnlinkPhase3 \/ T_RenamePhase3
    \/ T_AttrChangePhase3
    \/ T_CreateFailed \/ T_UnlinkFailed \/ T_RenameFailed
    \/ T_RenameFailed2 \/ T_Reresolve
    \/ T_ArriveSync \/ T_Syncfs \/ T_FsyncObject \/ T_SyncClearDirty \/ T_CacheDurable
    \/ T_Interrupt \/ T_InterruptArrives \/ T_Reply
    \/ T_BeginShutdown \/ T_StopCkpt \/ T_StopFlag
    \/ T_Crash \/ T_Restart \/ T_Recover \/ T_StartRun \/ T_ProbesDone
    \/ T_BackingStop \/ T_ExitedUnclean

TraceSpec == TraceInit /\ [][TraceNext]_<<vars, traceVars>>
=============================================================================
