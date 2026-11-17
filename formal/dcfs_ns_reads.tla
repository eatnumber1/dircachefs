\* SPDX-License-Identifier: MIT
--------------------------- MODULE dcfs_ns_reads ----------------------------
EXTENDS dcfs_base
(***************************************************************************)
(* Readdir and Readdirplus (DirCacheFS::ListCached, then "." and "..").   *)
(***************************************************************************)

\* A request that cannot go on replies EAGAIN, and is done: what a readdir
\* does when its listing cannot be recorded (ListingRefusal), and what an
\* unlink's or a rename's phase 1 did before P6-S1 (known_bugs/
\* rename_reply_eagain and unlink_reply_eagain: Phase1Refusal <-
\* ReplyEagain). docs/design.md forbids it: "waiting or ... retrying
\* without bound" (ReaddirNeverRefused, RenameNeverRefused,
\* UnlinkNeverRefused).
ReplyEagain(p, r, wait) == Reply(p, r, Rep("EAGAIN", {}))
\* What a readdir whose listing is still not listable after its one
\* population does: EAGAIN (DirCacheFS::ListCached).
ListingRefusal(p, r, wait) == ReplyEagain(p, r, wait)

\* ListCached: if the listing can be served (IsDirComplete), it is taken
\* from the cache (ListDir: the present rows) at once, before any syscall,
\* and that is the answer. Readdir then needs no syscall (ParentOf of the
\* root needs none); Readdirplus replies "." with EntryFor(D), which
\* refreshes D's attributes (BeginFill, then syscalls) if they are unknown.
\* Otherwise populate once (`attempts` 1) and check again; still not
\* listable, ListingRefusal. BugReaddirplusUnlocked: Readdirplus lists only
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
                                                 THEN NoRes ELSE list])
       ELSE /\ NoServe
            /\ IF r.attempts = 0
               THEN Syscall(p, [r EXCEPT !.pc = "PD_read", !.attempts = 1])
               ELSE ListingRefusal(p, r, "RD_wait")
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp

\* (Split so that limitations/atime_limits.tla can put a stamp of D's access
\* time around it: RDFrom <- RDFromStampingAtime.)
RDFrom(p, r) == RDFromCode(p, r)

RD(p) == At(p, "RD") /\ RDFrom(p, ps[p])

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
