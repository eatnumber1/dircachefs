\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE dcfs_ns_reads ----------------------------
EXTENDS dcfs_base
(***************************************************************************)
(* Readdir and Readdirplus (DirCacheFS::ListCached, then "." and "..").   *)
(***************************************************************************)

\* ListCached: if the whole listing can be served (every name known, for a
\* Readdir as far as that it is there), it is taken from the cache (ListDir: the
\* present and the listed rows) at once, before any syscall, and that is the
\* answer. Readdir then needs no syscall (ParentOf of the
\* root needs none); Readdirplus replies "." with EntryFor(D), which
\* refreshes D's attributes (BeginFill, then syscalls) if they are unknown.
\* Otherwise populate once (`attempts` 1) and check again; still not
\* listable, EAGAIN. BugReaddirplusUnlocked: Readdirplus lists only after
\* "."'s refresh, without checking again (finding readdirplus_unlocked).
RDFromCode(p, r) ==
    /\ IF DirListable(dbCur, r.kind)
       THEN LET list == ListRes(Listing(dbCur, r.kind)) IN
            IF r.kind # "readdirplus" \/ dbCur.attrValid
            THEN /\ Serve(list)
                 /\ Reply(p, r, Rep("ok", IF r.kind # "readdirplus" THEN {list}
                                       ELSE {list, AttrRes(dbCur.attr)}))
            ELSE /\ IF BugReaddirplusUnlocked THEN NoServe ELSE Serve(list)
                 /\ Syscall(p, [r EXCEPT !.pc = "RDP_stat", !.snap = seq,
                                         !.res = IF BugReaddirplusUnlocked
                                                 THEN NoRes ELSE list])
       ELSE /\ NoServe
            /\ IF r.attempts = 0
               THEN Syscall(p, [r EXCEPT !.pc = "PD_read", !.attempts = 1])
               ELSE Reply(p, r, Rep("EAGAIN", {}))
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp

\* A listing with unknown names, as a population leaves it, or a mutation that
\* could not record its result. Either the reply is what is known of it, with no
\* word that it is all (in the code: the known rows before the first unknown
\* one, once the reply holds an entry; listing.tla has the order), or an
\* unknown name is resolved alone first (ListResolves), and D is looked at
\* again. A name whose record another request kept out is not resolved again:
\* EAGAIN. One that was just found gone, and whose record failed alone
\* (AbsenceMayGoUnrecorded), is no part of the listing, so with every other name
\* known the reply is the whole. (The code goes past any number of such, the
\* model's request past the last alone. One is enough: what may go wrong is D
\* changing between a probe and the reply, and each is looked at by itself,
\* CanFill of its own snapshot; and dcfs has one request at a time.)
\*
\* So too with the names of the parts that were read while D is not complete
\* (Waits: by this request, or by one before it): then no reply is the whole.
Waits(r) == FillMayEnd /\ r.attempts \in {0, WaitingListing}
\* The name just found gone, unless D changed since: it may be there again.
JustGone(r) ==
    IF r.res.k = "gone" /\ CanFill(r.res.v) THEN {r.res.name}
    ELSE {}
\* What the reply says of it. (known_bugs/fill_ends_part_as_all overrides it
\* with ListRes: the reader takes it for the whole.)
KnownPart(s) == PartRes(s)
\* The reply of what is known.
KnownReplyFrom(p, r) ==
    LET all == dbCur.complete
               /\ \A x \in DNames \ JustGone(r) :
                    ~Unprobed(r.kind, dbCur.dent[x])
        part == IF all THEN ListRes(Listing(dbCur, r.kind))
                ELSE KnownPart(Listing(dbCur, r.kind)) IN
    /\ all \/ Listing(dbCur, r.kind) # {}
    /\ Serve(part)
    /\ IF r.kind # "readdirplus" \/ dbCur.attrValid
       THEN Reply(p, r, Rep("ok", IF r.kind # "readdirplus" THEN {part}
                                  ELSE {part, AttrRes(dbCur.attr)}))
       ELSE Syscall(p, [r EXCEPT !.pc = "RDP_stat", !.snap = seq,
                                 !.res = part, !.lk = None, !.cont = None])
RDPartFrom(p, r) ==
    /\ \/ KnownReplyFrom(p, r)
       \* No name read so far is after the reader's place: the next part.
       \/ /\ ~dbCur.complete
          /\ NoServe /\ Syscall(p, [r EXCEPT !.pc = "PD_read", !.attempts = 1])
       \/ /\ r.res.k \in {"found", "neg", "gone"}
          /\ Unprobed(r.kind, dbCur.dent[r.res.name])
          /\ JustGone(r) = {}
          /\ NoServe /\ Reply(p, r, Rep("EAGAIN", {}))
       \/ \E n \in {x \in DNames \ {r.res.name} :
                      Unprobed(r.kind, dbCur.dent[x])} :
            /\ NoServe
            /\ Syscall(p, [r EXCEPT !.pc = "RN_probe", !.lk = n,
                                    !.cont = "RD"])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp

\* (Split so that limitations/atime_limits.tla can put a stamp of D's access
\* time around it: RDFrom <- RDFromStampingAtime.)
RDFrom(p, r) ==
    IF ~DirListable(dbCur, r.kind) /\ (dbCur.complete \/ Waits(r))
    THEN RDPartFrom(p, r) ELSE RDFromCode(p, r)

RD(p) == At(p, "RD") /\ RDFrom(p, ps[p])

\* Readdirplus: FillAttrs(D), and the reply (the listing taken before the
\* refresh). BugReaddirplusUnlocked: ListDir now, without checking
\* IsDirComplete again.
RDPFill(p) ==
    /\ At(p, "RDP_fill")
    /\ IF CanFill(ps[p].snap)
       THEN Commit(DFillRow(ps[p]), FALSE)
       ELSE UnchangedDB
    /\ IF BugReaddirplusUnlocked
       THEN Serve(ListRes(Listing(dbCur, "readdirplus")))
       ELSE NoServe
    /\ Reply(p, ps[p], Rep("ok", {IF BugReaddirplusUnlocked
                           THEN ListRes(Listing(dbCur, "readdirplus"))
                           ELSE ps[p].res,
                           AttrRes(ps[p].rdVer)}))
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED stamp

(***************************************************************************)
(* Getattr of D (DirCacheFS::Getattr -> EntryFor -> FreshAttr), and the   *)
(* refreshes of D's attributes that end every mutation.                    *)
(***************************************************************************)

\* Valid attributes are served from the cache; otherwise RefreshAttrs:
\* BeginFill, then OpenNode and statx.
GAFrom(p, r) ==
    /\ IF dbCur.attrValid
       THEN Serve(AttrRes(dbCur.attr))
            /\ Reply(p, r, Rep("ok", {AttrRes(dbCur.attr)}))
       ELSE NoServe /\ Syscall(p, [r EXCEPT !.pc = "GA_stat", !.snap = seq])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp

\* A statx of D (the label says for which request step).
Stat(p, label, next) ==
    /\ At(p, label)
    /\ \E bad \in BadTimeChoices :
         AfterSyscall(p, [ps[p] EXCEPT !.pc = next, !.rdVer = bCur.ver,
                                       !.rdBad = bad])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* FillAttrs(D) with the slot's snapshot, then the reply (for a
\* getattr: what the statx read, not served from the cache; for a
\* mutation: success).
FillAttrsAndReply(p, label) ==
    /\ At(p, label)
    /\ IF CanFill(ps[p].snap)
       THEN Commit(DFillRow(ps[p]), FALSE)
       ELSE UnchangedDB
    /\ Reply(p, ps[p], IF ps[p].kind = "getattr"
                THEN Rep("ok", {AttrRes(ps[p].rdVer)}) ELSE Rep("ok", {}))
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED <<servedWrong, stamp>>

=============================================================================
