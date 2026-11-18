\* SPDX-License-Identifier: MIT
--------------------------- MODULE dcfs_ns_reads ----------------------------
EXTENDS dcfs_base
(***************************************************************************)
(* Readdir and Readdirplus (DirCacheFS::ListCached, then "." and "..").   *)
(***************************************************************************)

\* A request that cannot go on replies EAGAIN, and is done: what a readdir
\* whose listing cannot be recorded did before F818, and what an unlink's
\* or a rename's phase 1 did before P6-S1 (known_bugs/readdir_reply_eagain:
\* ListingRefusal <- ReplyEagain; rename_reply_eagain and
\* unlink_reply_eagain: Phase1Refusal <- ReplyEagain). A FUSE operation
\* keeps the contract of its backing syscall
\* (docs/rules/design/fuse-op-keeps-backing-contract.md): rename's is
\* atomicity, so an internal conflict is resolved "by waiting or by
\* retrying without bound, never reported"; getdents64's and unlink's
\* have no EAGAIN (getdents(2) and unlink(2), ERRORS, Linux man-pages
\* 6.7), so a listing or an unlink waits too (ReaddirNeverRefused,
\* RenameNeverRefused, UnlinkNeverRefused).
ReplyEagain(p, r, wait) == Reply(p, r, Rep("EAGAIN", {}))
\* What a request that cannot go on yet does instead: it writes nothing,
\* waits at `wait` (RD_wait, U_wait, R_wait) and starts again once what
\* kept it from going on has ended, without bound. The wait gives up the
\* daemon's one thread (`running`), else the change it waits for could
\* never end.
WaitToRetry(p, r, wait) ==
    /\ ps' = [ps EXCEPT ![p] = [r EXCEPT !.pc = wait]]
    /\ running' = None
\* Whether a listing's wait holds new mutations of D back. Not the design
\* with NoListingHold: the wait F818 had before the ruling, which
\* limitations/readdir_retry_defeated keeps (ListingWaitHolds <-
\* NoListingHold).
ListingWaitHolds == TRUE
NoListingHold == FALSE

\* What a readdir whose listing is still not listable after its one
\* population does (followups row F818): it waits (RD_wait) until no
\* mutation of D is in flight, then checks and populates again (RDRetry).
\* The wait is an interruption point (InterruptPcs): interrupted there,
\* the readdir replies EINTR, having listed nothing.
\* From the wait on, until it has recorded its listing or replied, it
\* keeps new mutations of D from starting (`hold`; foreman Brooks's
\* ruling, option (a)): each waits (M_blocked, dcfs_phase1.tla) until
\* that listing has, while those already in flight end, so the population
\* after the wait records (limitations/readdir_retry_defeated: without the
\* hold, a mutation starting during each population could starve the
\* listing).
\* The code replies EAGAIN (DirCacheFS::ListCached, TODO(coroutines)):
\* known_bugs/readdir_reply_eagain and Trace.cfg override this with
\* ReplyEagain.
ListingRefusal(p, r, wait) ==
    WaitToRetry(p, [r EXCEPT !.hold = ListingWaitHolds], wait)

\* F818, the merge (ListingMerges, dcfs_base.tla): a readdir whose
\* population left D not listable (a name it skipped is still unknown)
\* replies the listing it read (`res`), neither waiting nor reading again:
\* the backing filesystem's own answer during the request
\* (ReplyObservable), where getdents64 is not atomic past one call either
\* (PDRead). Readdirplus refreshes "." as after a listing from the cache.
ReplyListingRead(p, r) ==
    IF r.kind = "readdir" \/ dbCur.attrValid
    THEN Reply(p, r, Rep("ok", IF r.kind = "readdir" THEN {r.res}
                              ELSE {r.res, AttrRes(dbCur.attr)}))
    ELSE Syscall(p, [r EXCEPT !.pc = "RDP_stat", !.snap = seq])

\* ListCached: if the listing can be served (IsDirComplete), it is taken
\* from the cache (ListDir: the present rows) at once, before any syscall,
\* and that is the answer. Readdir then needs no syscall (ParentOf of the
\* root needs none); Readdirplus replies "." with EntryFor(D), which
\* refreshes D's attributes (BeginFill, then syscalls) if they are unknown.
\* Otherwise populate once (`attempts` 1) and check again; still not
\* listable, ListingRefusal. A listing served stops holding mutations of
\* D back (`hold`): a readdirplus's refresh of "." comes after it has
\* listed. BugReaddirplusUnlocked: Readdirplus lists only
\* after "."'s refresh, without checking again (finding
\* readdirplus_unlocked).
RDFromCode(p, r) ==
    /\ IF DirListable(dbCur)
       THEN LET list == ListRes(Listing(dbCur)) IN
            IF r.kind = "readdir" \/ dbCur.attrValid
            THEN /\ Serve(list)
                 /\ Reply(p, r, Rep("ok", IF r.kind = "readdir" THEN {list}
                                       ELSE {list, AttrRes(dbCur.attr)}))
            ELSE /\ IF BugReaddirplusUnlocked THEN NoServe ELSE Serve(list)
                 /\ Syscall(p, [r EXCEPT !.pc = "RDP_stat", !.snap = seq,
                                         !.res = IF BugReaddirplusUnlocked
                                                 THEN NoRes ELSE list,
                                         !.hold = FALSE])
       ELSE /\ NoServe
            /\ IF r.attempts = 0
               THEN Syscall(p, [r EXCEPT !.pc = "PD_read", !.attempts = 1])
               ELSE IF ListingMerges THEN ReplyListingRead(p, r)
               ELSE ListingRefusal(p, r, "RD_wait")
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp

\* (Split so that limitations/atime_limits.tla can put a stamp of D's access
\* time around it: RDFrom <- RDFromStampingAtime.)
RDFrom(p, r) == RDFromCode(p, r)

RD(p) == At(p, "RD") /\ RDFrom(p, ps[p])

\* The end of a readdir's wait: once no mutation of D is in flight (one
\* in flight is what keeps a population from recording the listing:
\* CanFill), check again, with its one population to spend again.
RDRetry(p) ==
    /\ At(p, "RD_wait") /\ inflight = 0
    /\ Then(p, [ps[p] EXCEPT !.pc = "RD", !.attempts = 0])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* Readdirplus: FillAttrs(D), and the reply (the listing taken before the
\* refresh). BugReaddirplusUnlocked: ListDir now, without checking
\* IsDirComplete again.
RDPFill(p) ==
    /\ At(p, "RDP_fill")
    /\ IF CanFill(ps[p].snap)
       THEN Commit([dbCur EXCEPT !.attrValid = TRUE, !.attr = ps[p].rdVer],
                   FALSE)
       ELSE UnchangedDB
    /\ IF BugReaddirplusUnlocked THEN Serve(ListRes(Listing(dbCur)))
       ELSE NoServe
    /\ Reply(p, ps[p], Rep("ok", {IF BugReaddirplusUnlocked
                           THEN ListRes(Listing(dbCur)) ELSE ps[p].res,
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
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = next, !.rdVer = bCur.ver])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* backing::FillAttrs(D) with the slot's snapshot, then the reply (for a
\* getattr: what the statx read, not served from the cache; for a
\* mutation: success).
FillAttrsAndReply(p, label) ==
    /\ At(p, label)
    /\ IF CanFill(ps[p].snap)
       THEN Commit([dbCur EXCEPT !.attrValid = TRUE, !.attr = ps[p].rdVer],
                   FALSE)
       ELSE UnchangedDB
    /\ Reply(p, ps[p], IF ps[p].kind = "getattr"
                THEN Rep("ok", {AttrRes(ps[p].rdVer)}) ELSE Rep("ok", {}))
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED <<servedWrong, stamp>>

=============================================================================
