\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE dcfs_ns_mutations --------------------------
EXTENDS dcfs_phase1
(* Create (DirCacheFS::CreateChild; Mknod, Mkdir, Symlink, Create), and   *)
(* "linkcreate": the link of an unnamed O_TMPFILE file into D (step 23.4; *)
(* DirCacheFS::Link of a file Tmpfile made). To D the second is a create  *)
(* too: a new object appears under a name that did not exist; the only    *)
(* difference is that the code knows which object, so its phase 3 needs  *)
(* no probe (backing::RecordNewLink links the name to the file's row).    *)

(* Phase 3 is one transaction (russ, 2026-12-13, row F1513): after a       *)
(* mutation's syscall the code reads what it will record -- a create's     *)
(* probe, D's statx (and E's, for a rename across them) -- with the        *)
(* mutation still in flight, then commits the names and the attributes in  *)
(* one transaction, then Mutation::End. Each directory's attributes are    *)
(* recorded only if the mutation still Owns it (DirAttrsOwned; E's,       *)
(* EAttrsOwned): no other mutation of it began or ended since phase 1, so  *)
(* none changed them between the statx and the commit. Before, phase 3     *)
(* committed the names, Ended, and then refreshed each directory's         *)
(* attributes as an ordinary fill (a snapshot after the End, a statx, a    *)
(* second commit under CanFill): RefreshAfterEnd, which Trace.cfg keeps    *)
(* until the code and the recorder change, and which known_bugs/           *)
(* phase3_refresh_after_end shows breaks Phase3OneCommit.                  *)
RefreshInPhase3 == TRUE
RefreshAfterEnd == FALSE
\* Whether phase 3 may record D's attributes: Owns(D)
\* (known_bugs/phase3_attrs_unowned overrides it with DirAttrsUnowned).
DirAttrsOwned(r) == Owns(r)
\* Not the code: D's attributes recorded whoever else is in flight.
DirAttrsUnowned(r) == TRUE
EAttrsOwned(r) == OwnsE(r)
\* A rename's (known_bugs/phase3_e_attrs_unowned overrides it alone, so
\* that its counterexample is a rename's record).
RenameEAttrsOwned(r) == EAttrsOwned(r)
\* Not the code: E's attributes recorded whoever else is in flight on E.
EAttrsUnowned(r) == TRUE
\* Row d with D's attributes as phase 3 records them: what the statx read
\* if the mutation may (DirAttrsOwned), unknown if the time is no time;
\* else as d has them (unknown since phase 1).
Phase3DAttrs(d, r) ==
    IF DirAttrsOwned(r) THEN DAttrs(d, r, TimeRecordable(r)) ELSE d
\* ... and E's, for a rename across D and E, read into rdEVer and rdEBad.
Phase3EAttrs(d, r) ==
    IF Cross(r) /\ RenameEAttrsOwned(r)
    THEN EAttrs(d, [r EXCEPT !.rdVer = r.rdEVer, !.rdBad = r.rdEBad],
                TimeRecordable([r EXCEPT !.rdBad = r.rdEBad]))
    ELSE d

\* Phase 1 (cache::BeginCreate): the name unknown, D's attributes unknown
\* (not with BugCreateKeepsParentAttrs), D dirty. Then OpenNode(D) and the
\* create syscall.
C1From(p, r) ==
    /\ BeginMutation({r.n}, ~BugCreateKeepsParentAttrs)
    /\ Syscall(p, InFlight(r, "C_sys"))
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 2: mkdirat/openat(O_CREAT)/... (or a linkcreate's linkat): EEXIST
\* if the name exists. A linkcreate's object is the unnamed file, new to D
\* (a fresh identity), and its phase 3 is next, knowing it.
CSys(p) ==
    /\ At(p, "C_sys")
    /\ LET n == ps[p].n IN
       IF bCur.names[n] = NoObj
       THEN /\ stamp' = stamp + 1
            /\ MutSyscall(p,
                   IF ps[p].kind = "linkcreate"
                   THEN [ps[p] EXCEPT !.pc = IF RefreshInPhase3 THEN "C_dstat"
                                             ELSE "C_rec",
                                      !.rdObj = Obj(stamp), !.eff = "ok"]
                   ELSE [ps[p] EXCEPT !.pc = "C_probe", !.eff = "ok"],
                   [bCur EXCEPT !.names = [@ EXCEPT ![n] = Obj(stamp)],
                               !.ver = stamp])
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "C_fail",
                                             !.eff = "EEXIST"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* Phase 3, backing::RecordNewChild: probe the new name. Then D's statx
\* (C_dstat, a Stat), with the mutation in flight.
CProbe(p) ==
    /\ At(p, "C_probe")
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = IF RefreshInPhase3 THEN "C_dstat"
                                            ELSE "C_rec",
                                     !.rdObj = bCur.names[ps[p].n]])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 3: in one transaction, the dentry if the mutation still Owns(D)
\* and D's attributes as its statx read them (Phase3DAttrs); then
\* Mutation::End and the reply. (RefreshAfterEnd: the dentry alone, End,
\* then RefreshAttrsFromFd(D) as a fill: BeginFill, statx.) A probe that
\* found nothing (the name vanished) fails RecordNewChild: End, and the
\* error is replied.
CRec(p) ==
    /\ At(p, "C_rec")
    /\ LET r == ps[p]
           n == r.n
           o == r.rdObj
           d == IF Owns(r) THEN [dbCur EXCEPT !.dent[n] = o] ELSE dbCur
       IN IF o = NoObj
          THEN UnchangedDB /\ EndMutation(TRUE)
               /\ Reply(p, r, Rep("ENOENT", {}))
          ELSE IF RefreshInPhase3
          THEN /\ Commit(Restore(r, Phase3DAttrs(d, r)), FALSE)
               /\ EndMutation(TRUE)
               /\ Reply(p, r, Rep("ok", {}))
          ELSE /\ Commit(Restore(r, d), FALSE)
               /\ EndMutation(TRUE)
               /\ Syscall(p, [r EXCEPT !.pc = "C_stat", !.snap = seq + 1,
                                       !.mseq = 0, !.rdObj = NoObj,
                                       !.was = FALSE])
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* A failed phase 2: Mutation::End, then ReresolveAfterFailure (a
\* LookupOrPopulate of the name); the syscall's error is replied.
Fail(p, label, name, cont) ==
    /\ At(p, label)
    /\ EndMutationOf(ps[p], TRUE)
    /\ Then(p, [ps[p] EXCEPT !.pc = "LK", !.lk = name, !.cont = cont,
                             !.mseq = 0, !.emseq = 0, !.was = FALSE])
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>

(* A change of D's own attributes (step 12.11): DirCacheFS::Setattr,      *)
(* Setxattr and Removexattr (an xattr change changes D's ctime), and the   *)
(* flag-setting Ioctl (FS_IOC_SETFLAGS, FS_IOC_FSSETXATTR) of D. Phase 1   *)
(* marks D's attributes unknown and D dirty; the syscall changes them; D's *)
(* statx; phase 3 records D's attributes if the mutation still Owns D,     *)
(* then Mutation::End (RefreshAfterEnd: End with no record of its own,     *)
(* then a refresh, as a fill). The model's attribute change never fails   *)
(* (a trace with a failed one is cut there).                               *)

\* Phase 1 (cache::BeginAttrChange, BeginXattrChange): D's attributes
\* unknown, D dirty. Then the interruption point and the syscall.
A1From(p, r) ==
    /\ BeginMutation({}, TRUE)
    /\ Syscall(p, InFlight(r, "A_sys"))
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 2: chmod/utimensat/setxattr/ioctl...: D's attributes change.
ASys(p) ==
    /\ At(p, "A_sys")
    /\ stamp' = stamp + 1
    /\ MutSyscall(p, [ps[p] EXCEPT !.pc = IF RefreshInPhase3 THEN "A_dstat"
                                          ELSE "A3",
                                   !.eff = "ok"],
                   [bCur EXCEPT !.ver = stamp])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* The end of an attribute change: Mutation::End (known_bugs/
\* attr_change_end_skipped overrides it with AttrChangeEndSkipped).
AttrChangeEnd == EndMutation(FALSE)
\* Not the code: an attribute change that never Ends (8.2's mutation
\* survivors: a deleted Mutation::End after copy_file_range, fallocate,
\* setattr), its guard left raised.
AttrChangeEndSkipped == UNCHANGED <<seq, inflight, eseq, durableD, ge, fm>>

\* Phase 3 after D's statx (A_dstat): D's attributes if the mutation still
\* Owns D, Mutation::End, the reply. (RefreshAfterEnd: Mutation::End, then
\* the refresh, RefreshAttrs or RefreshAttrsFromFd: its fill snapshot,
\* taken right after the End, then OpenNode and statx.)
A3(p) ==
    /\ At(p, "A3")
    /\ AttrChangeEnd
    /\ IF RefreshInPhase3
       THEN /\ IF DirAttrsOwned(ps[p])
               THEN Commit(Phase3DAttrs(dbCur, ps[p]), FALSE)
               ELSE UnchangedDB
            /\ Reply(p, ps[p], Rep("ok", {}))
       ELSE /\ UnchangedDB
            /\ Syscall(p, [ps[p] EXCEPT !.pc = "A_stat", !.snap = seq',
                                         !.mseq = 0])
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

(* Unlink and Rmdir (DirCacheFS::RemoveChild). *)

\* After resolving the name: ENOENT, or phase 1 (cache::BeginRemove: the
\* name and D's attributes unknown, D dirty), then the unlinkat syscall.
\* The code's phase 1 cannot refuse: with the kernel's lock no change of
\* D's entries overlaps the resolve (Phase1Verifies, NotRefusedUnderTheLock).
\* Without the lock, where Phase1Verifies fails, Phase1Refusal: the request
\* writes nothing, waits at `wait` (U_wait, R_wait) until no change of D's
\* entries is in flight, and resolves again (Retry), without bound
\* (docs/design.md, "waiting or ... retrying without bound"). The code has
\* no such path, relying on the lock: it is what a multi-threaded dcfs must
\* implement, by a retry or a wait that blocks the overlapping change. The
\* wait gives up the daemon's one thread (`running`), else the change it
\* waits for could never end. known_bugs/rename_reply_eagain and
\* unlink_reply_eagain override it with ReplyEagain, the model before
\* P6-S1: EAGAIN, which docs/design.md forbids.
WaitToRetry(p, r, wait) ==
    /\ ps' = [ps EXCEPT ![p] = [r EXCEPT !.pc = wait]]
    /\ running' = None
Phase1Refusal(p, r, wait) == WaitToRetry(p, r, wait)
ReplyEagain(p, r, wait) == Reply(p, r, Rep("EAGAIN", {}))
\* The snapshot of D's entries a request takes when it resolves again.
\* known_bugs/rename_no_retry_progress overrides it with
\* StaleRetrySnapshot, which keeps the one it took at its arrival.
RetrySnapshot(r) == ResolveSnapshot
StaleRetrySnapshot(r) == r.rsnap
\* The wait's end: once no change of D's entries is in flight, resolve the
\* first name again (continuing at `cont`), with a fresh snapshot. The
\* request keeps its `win`: its answers are still the backing's since its
\* call.
Retry(p, label, cont) ==
    /\ At(p, label) /\ ~EntriesInFlight
    /\ Then(p, [ps[p] EXCEPT !.pc = "LK", !.lk = ps[p].n, !.cont = cont,
                             !.res = NoRes, !.src = NoObj, !.dst = NoObj,
                             !.rsnap = RetrySnapshot(ps[p])])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
U1(p) ==
    /\ At(p, "U1")
    /\ LET r == ps[p] IN
       IF r.res.k = "neg"
       THEN /\ Reply(p, r, Rep("ENOENT", {r.res}))
            /\ UnchangedDB /\ UnchangedGuards
       ELSE IF Phase1Verifies(r)
       THEN /\ BeginMutation({r.n}, TRUE)
            /\ Syscall(p, [InFlight(r, "U_sys") EXCEPT !.rsnap = 0])
       ELSE /\ UnchangedDB /\ UnchangedGuards
            /\ Phase1Refusal(p, r, "U_wait")
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 2: unlinkat(D, name): ENOENT if the name is gone.
USys(p) ==
    /\ At(p, "U_sys")
    /\ LET n == ps[p].n IN
       IF bCur.names[n] # NoObj
       THEN /\ stamp' = stamp + 1
            /\ MutSyscall(p, [ps[p] EXCEPT !.pc = IF RefreshInPhase3
                                                 THEN "U_dstat" ELSE "U3",
                                          !.eff = "ok"],
                           [bCur EXCEPT !.names = [@ EXCEPT ![n] = NoObj],
                                       !.ver = stamp])
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "U_fail",
                                             !.eff = "ENOENT"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* Phase 3 after D's statx (U_dstat): in one transaction the name absent
\* (SetNegative) if Owns(D) and D's attributes (Phase3DAttrs); End; the
\* reply. (RefreshAfterEnd: the name, End, then RefreshAttrs(D) as a fill:
\* BeginFill, then OpenNode and statx.)
U3(p) ==
    /\ At(p, "U3")
    /\ LET r == ps[p]
           d == IF Owns(r) THEN [dbCur EXCEPT !.dent[r.n] = Absent] ELSE dbCur
       IN
       /\ Commit(Restore(r, IF RefreshInPhase3 THEN Phase3DAttrs(d, r) ELSE d),
                 FALSE)
       /\ EndMutation(TRUE)
       /\ IF RefreshInPhase3
          THEN Reply(p, r, Rep("ok", {}))
          ELSE Syscall(p, [r EXCEPT !.pc = "U_stat", !.snap = seq + 1,
                                    !.mseq = 0, !.was = FALSE])
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

(* Rename within D (DirCacheFS::Rename): flags 0, RENAME_NOREPLACE or     *)
(* RENAME_EXCHANGE (`fl`: "none", "noreplace", "exchange"; RenameFlags).  *)
(* RENAME_WHITEOUT (`fl` "whiteout"; followups row F321): one backing     *)
(* step, m names what n named and n a new object (the whiteout), which    *)
(* phase 3 leaves unknown. P6-S7: or between D and E (Cross: either name  *)
(* is E's), a move or an exchange; its phase 1 marks E as it marks D      *)
(* (RenameMarks), its phase 3 records each name if it owns that name's    *)
(* directory, and it refreshes D's attributes, then E's                   *)
(* (RefreshAfterRename).                                                  *)

\* After resolving the source: ENOENT, or resolve the destination.
R0(p) ==
    /\ At(p, "R0")
    /\ IF ps[p].res.k = "neg"
       THEN Reply(p, ps[p], Rep("ENOENT", {ps[p].res}))
       ELSE Then(p, [ps[p] EXCEPT !.pc = "LK", !.src = ps[p].res.o,
                                  !.res = NoRes, !.lk = ps[p].m,
                                  !.cont = "R1"])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* After resolving the destination: a RENAME_EXCHANGE with none replies
\* ENOENT. Else phase 1 (cache::BeginRename): both names and D's
\* attributes unknown, D dirty (RenameMarks: what phase 1 writes of cache
\* d), then renameat2; an exchange keeps the destination it resolved
\* (`dst`). As in U1, the code's cannot refuse; without the lock,
\* Phase1Refusal where Phase1Verifies fails.
\* BugRenameStaleSource: no test, even without the lock (finding
\* rename_stale_source: phase 3 links the source it resolved under the new
\* name, which another rename moved meanwhile).
\* (P6-S7: and if a name is E's, E's attributes unknown and E dirty,
\* MarkUnknownE.)
MarkUnknownE(d, names) ==
    IF names \cap ENames # {}
    THEN [d EXCEPT !.eattrValid = FALSE, !.eattr = 0, !.edirty = TRUE]
    ELSE d
RenameMarks(r, d) == MarkUnknownE(MarkUnknown(d, {r.n, r.m}, TRUE), {r.n, r.m})
R1(p) ==
    /\ At(p, "R1")
    /\ LET r == ps[p] IN
       IF r.fl = "exchange" /\ r.res.k = "neg"
       THEN /\ Reply(p, r, Rep("ENOENT", {r.res}))
            /\ UnchangedDB /\ UnchangedGuards
       ELSE IF BugRenameStaleSource \/ Phase1Verifies(r)
       THEN /\ BeginWith(RenameMarks(r, dbCur), {r.n, r.m})
            /\ Syscall(p, [InFlight(r, "R_sys") EXCEPT
                             !.rsnap = 0,
                             !.dst = IF r.fl = "exchange" THEN r.res.o
                                     ELSE NoObj])
       ELSE /\ UnchangedDB /\ UnchangedGuards
            /\ Phase1Refusal(p, r, "R_wait")
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Whether renameat2 may fail with an error the model does not tell apart
\* ("EREFUSED": ENOTEMPTY, EACCES, EXDEV, ENOSPC, ...), changing nothing:
\* off (the rename configurations: RenameCanRefuse <- CanFail).
RenameCanRefuse == FALSE
\* What renameat2(D, n, D, m) with flags fl makes of D's names o, when it
\* succeeds: a swap for RENAME_EXCHANGE, else m names what n named and n
\* nothing, or for RENAME_WHITEOUT a new object, the whiteout (RSys;
\* RenameObservedAtomic).
RenamedNames(o, n, m, fl) ==
    IF fl = "exchange" THEN [o EXCEPT ![m] = o[n], ![n] = o[m]]
    ELSE IF fl = "whiteout" THEN [o EXCEPT ![m] = o[n], ![n] = Obj(stamp)]
    ELSE [o EXCEPT ![m] = o[n], ![n] = NoObj]
\* Phase 2: renameat2(D, n, D, m, fl) on what the names hold now: ENOENT if
\* n is gone, or if m is for a RENAME_EXCHANGE; EEXIST if m exists for a
\* RENAME_NOREPLACE; ENOTDIR or EISDIR if m exists and is not of n's type
\* (a directory over a file, a file over a directory: rename(2); not for an
\* exchange, which swaps any two); else n's object moves over m
\* (RenamedNames: the two swap for an exchange). The kernel answers
\* ENOTDIR and EISDIR itself, before the request reaches dcfs
\* (vfs_rename's may_delete_dentry of the target, fs/namei.c:6133-6135 and
\* 3736-3742 of Linux 7.3-rc7); here the backing does, after phase 1, and the request
\* takes ENOENT's and EEXIST's failure path (R_fail): more than the code
\* does, where the kernel's refusal reaches no phase 1. A rename across D
\* and E changes E's attributes (its mtime, ctime and, for a directory,
\* nlink) with D's.
RenameTypeError(o, t) ==
    IF IsDir(o) /\ ~IsDir(t) THEN "ENOTDIR" ELSE "EISDIR"
RSys(p) ==
    /\ At(p, "R_sys")
    /\ LET r == ps[p]
           o == bCur.names[r.n]
           t == bCur.names[r.m]
           fails == IF o = NoObj THEN "ENOENT"
                    ELSE IF r.fl = "exchange" /\ t = NoObj
                    THEN "ENOENT"
                    ELSE IF r.fl = "noreplace" /\ t # NoObj
                    THEN "EEXIST"
                    ELSE IF r.fl # "exchange" /\ t # NoObj
                            /\ IsDir(o) # IsDir(t)
                    THEN RenameTypeError(o, t)
                    ELSE None
           Failed(e) ==
               /\ UNCHANGED <<bCur, bSeq, stamp>>
               /\ AfterSyscall(p, [r EXCEPT !.pc = "R_fail", !.eff = e])
       IN \/ /\ fails = None
             /\ stamp' = stamp + 1
             /\ MutSyscall(p, [r EXCEPT !.pc = IF RefreshInPhase3 THEN "R_dstat"
                                              ELSE "R3",
                                       !.eff = "ok"],
                   [bCur EXCEPT !.names = RenamedNames(@, r.n, r.m, r.fl),
                               !.ver = stamp,
                               !.ever = IF Cross(r) THEN stamp ELSE @])
          \/ fails # None /\ Failed(fails)
          \/ RenameCanRefuse /\ Failed("EREFUSED")
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* Phase 3 after the statx of D (R_dstat) and, across D and E, of E
\* (R_estat), one transaction: m -> the source (resolved before phase 1,
\* and verified by it) if the mutation Owns m's directory, n absent (for a
\* whiteout WhiteoutEntry: unknown), or for an exchange n -> the
\* destination, if it Owns n's (each directory's test of its own guard,
\* R3Owns: D's or E's); and each directory's attributes if it Owns that
\* directory (Phase3DAttrs, Phase3EAttrs). End; the reply.
\* (RefreshAfterEnd: the names, End, then RefreshAfterRename's
\* RefreshAttrs(D) as a fill.)
\* What phase 3 records for the name a whiteout was left at: unknown (the
\* whiteout is a new object the transaction did not see).
WhiteoutEntry(cur) == cur
R3Owns(r, x) == IF x \in ENames THEN OwnsE(r) ELSE Owns(r)
R3(p) ==
    /\ At(p, "R3")
    /\ LET r == ps[p]
           d1 == IF R3Owns(r, r.m) THEN [dbCur EXCEPT !.dent[r.m] = r.src]
                 ELSE dbCur
           d2 == IF R3Owns(r, r.n)
                 THEN [d1 EXCEPT !.dent[r.n] = IF r.fl = "exchange" THEN r.dst
                                               ELSE IF r.fl = "whiteout"
                                               THEN WhiteoutEntry(@)
                                               ELSE Absent]
                 ELSE d1
       IN
       /\ Commit(Restore(r, IF RefreshInPhase3
                            THEN Phase3EAttrs(Phase3DAttrs(d2, r), r)
                            ELSE d2), FALSE)
       /\ EndMutationOf(r, TRUE)
       /\ IF RefreshInPhase3
          THEN Reply(p, r, Rep("ok", {}))
          ELSE Syscall(p, [r EXCEPT !.pc = "R_stat", !.snap = seq + 1,
                                    !.mseq = 0, !.emseq = 0, !.src = NoObj,
                                    !.dst = NoObj, !.was = FALSE])
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 3's transaction fails after the rename's syscall (a full cache
\* disk; audit-races F7, rename.sh's phase3-failure-still-succeeds):
\* nothing is committed, the names and the attributes stay unknown,
\* Mutation::End, and the reply (0). (RefreshAfterEnd: the refresh, then
\* the reply, as after R3.) Phase3CanFail enables it, and a create's
\* (FCRecFailed): off but in the configurations of step 23.11 and the
\* rename configurations.
Phase3CanFail == FALSE
R3Failed(p) ==
    /\ Phase3CanFail /\ At(p, "R3")
    /\ EndMutationOf(ps[p], TRUE)
    /\ IF RefreshInPhase3
       THEN Reply(p, ps[p], Rep("ok", {}))
       ELSE Syscall(p, [ps[p] EXCEPT !.pc = "R_stat", !.snap = seq + 1,
                                     !.mseq = 0, !.emseq = 0, !.src = NoObj,
                                     !.dst = NoObj, !.was = FALSE])
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>

\* RefreshAfterRename: D's refresh, as FillAttrsAndReply; for a rename
\* across D and E (P6-S7) E's after it, with its own fill snapshot
\* (cache::BeginFill of E, in the same stretch of code as D's FillAttrs),
\* its statx and FillAttrs(E), then the reply (REStat, REFill).
\* The order is abstracted: the code refreshes `parent`, then `newparent`
\* (dir_cache_fs.cc:1490-1493), so for a rename from E to D it refreshes E
\* first, and the model always refreshes D first. Sound, since each refresh
\* is its own snapshot (BeginFill), statx and FillAttrs of one directory,
\* recorded only under that directory's guard (CanFill, EFillAllowed), and
\* reads or writes nothing of the other's; the two steps commute, and an
\* interleaved step of another request sees either order's states in both.
RFill(p) ==
    /\ At(p, "R_fill")
    /\ LET r == ps[p] IN
       IF Cross(r)
       THEN /\ IF CanFill(r.snap)
               THEN Commit(DFillRow(r), FALSE)
               ELSE UnchangedDB
            /\ Syscall(p, [r EXCEPT !.pc = "RE_stat", !.snap = ge.seq])
            /\ UnchangedBacking /\ UnchangedGuards
            /\ UNCHANGED <<servedWrong, stamp>>
       ELSE FillAttrsAndReply(p, "R_fill")
\* A statx of E.
REStat(p) ==
    /\ At(p, "RE_stat")
    /\ \E bad \in BadTimeChoices :
         AfterSyscall(p, [ps[p] EXCEPT !.pc = "RE_fill", !.rdVer = bCur.ever,
                                       !.rdBad = bad])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
\* backing::FillAttrs(E) if CanFillE (known_bugs/rename_e_fill_unguarded
\* overrides it), then the reply.
EFillAllowed(s) == CanFillE(s)
REFill(p) ==
    /\ At(p, "RE_fill")
    /\ IF EFillAllowed(ps[p].snap)
       THEN Commit(EFillRow(ps[p]), FALSE)
       ELSE UnchangedDB
    /\ Reply(p, ps[p], Rep("ok", {}))
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 3's one transaction fails (Phase3CanFail; row F1513) for a
\* create, a linkcreate, an unlink or an attribute change of D as R3Failed
\* for a rename: nothing is committed, the names and the attributes stay
\* unknown, Mutation::End, and the reply (CRecFailedReply): a create's
\* EEXIST (CreatedButNotCompleted: the object exists, but the reply cannot
\* name it by a row); a linkcreate's 0, its entry being the linked file's,
\* which DirCacheFS::Link names without a row of the name (the model's
\* reply carries no attributes); else 0.
CRecFailedReply(r) == IF r.kind = "create" THEN "EEXIST" ELSE "ok"
\* Not the code: EEXIST for a linkcreate too
\* (known_bugs/linkcreate_failed_phase3_eexist).
CRecFailedEexist(r) == "EEXIST"
CRecFailed(p) ==
    /\ Phase3CanFail /\ RefreshInPhase3 /\ At(p, "C_rec")
    /\ ps[p].rdObj # NoObj
    /\ EndMutation(TRUE)
    /\ Reply(p, ps[p], Rep(CRecFailedReply(ps[p]), {}))
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>
U3Failed(p) ==
    /\ Phase3CanFail /\ RefreshInPhase3 /\ At(p, "U3")
    /\ EndMutation(TRUE)
    /\ Reply(p, ps[p], Rep("ok", {}))
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>
A3Failed(p) ==
    /\ Phase3CanFail /\ RefreshInPhase3 /\ At(p, "A3")
    /\ AttrChangeEnd
    /\ Reply(p, ps[p], Rep("ok", {}))
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>

\* The statx of E in phase 3 (RefreshInPhase3), after D's: E's version,
\* and whether its time is a time.
REStatInPhase3(p) ==
    /\ At(p, "R_estat")
    /\ \E bad \in BadTimeChoices :
         AfterSyscall(p, [ps[p] EXCEPT !.pc = "R3", !.rdEVer = bCur.ever,
                                       !.rdEBad = bad])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

(* "erename" (EKinds; row F1513): a rename of E within its own parent, an  *)
(* attribute change of E (its ctime) under no lock that excludes a rename  *)
(* across D and E (dcfs_base.tla's EKinds says why). As drename for D:     *)
(* phase 1 (cache::BeginRename of E's parent: E's attributes unknown, E    *)
(* dirty, kSync unless E is durably dirty) puts the mutation in flight on  *)
(* E alone (`emseq`); the syscall changes E's attributes; E's statx; phase *)
(* 3 records them if the mutation still Owns E (EAttrsOwned), Ends and     *)
(* replies. It is what lets E's guard in a rename's phase 3 matter:        *)
(* known_bugs/phase3_e_attrs_unowned.                                      *)
EA1From(p, r) ==
    LET sync == ~ge.durable /\ ~BugPhase1NotDurable
    IN /\ Commit([dbCur EXCEPT !.eattrValid = FALSE, !.eattr = 0,
                               !.edirty = TRUE], sync)
       /\ ge' = [seq |-> ge.seq + 1, inflight |-> ge.inflight + 1,
                 durable |-> ge.durable \/ sync]
       /\ UNCHANGED <<seq, inflight, eseq, durableD, fm>>
       /\ Syscall(p, [r EXCEPT !.pc = "EA_sys", !.emseq = ge.seq + 1])
       /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 2: renameat of E within its parent: E's attributes (its ctime)
\* change.
EASys(p) ==
    /\ At(p, "EA_sys")
    /\ stamp' = stamp + 1
    /\ MutSyscall(p, [ps[p] EXCEPT !.pc = "EA_stat", !.eff = "ok"],
                   [bCur EXCEPT !.ever = stamp])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* E's statx, with the mutation in flight.
EAStat(p) ==
    /\ At(p, "EA_stat")
    /\ \E bad \in BadTimeChoices :
         AfterSyscall(p, [ps[p] EXCEPT !.pc = "EA3", !.rdEVer = bCur.ever,
                                       !.rdEBad = bad])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 3: E's attributes if the mutation still Owns E, Mutation::End, the
\* reply.
EA3(p) ==
    /\ At(p, "EA3")
    /\ LET r == ps[p]
           read == [r EXCEPT !.rdVer = r.rdEVer, !.rdBad = r.rdEBad]
       IN /\ IF EAttrsOwned(r)
             THEN Commit(EAttrs(dbCur, read, TimeRecordable(read)), FALSE)
             ELSE UnchangedDB
          /\ EEndMutation
          /\ Reply(p, r, Rep("ok", {}))
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* After a failed rename re-resolved n: re-resolve m too.
RFail2(p) ==
    /\ At(p, "R_fail2")
    /\ Then(p, [ps[p] EXCEPT !.pc = "LK", !.lk = ps[p].m, !.cont = "Reply",
                             !.res = NoRes, !.src = NoObj, !.dst = NoObj])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

=============================================================================
