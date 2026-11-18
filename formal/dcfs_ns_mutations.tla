\* SPDX-License-Identifier: MIT
------------------------- MODULE dcfs_ns_mutations --------------------------
EXTENDS dcfs_phase1
(* Create (DirCacheFS::CreateChild; Mknod, Mkdir, Symlink, Create), and   *)
(* "linkcreate": the link of an unnamed O_TMPFILE file into D (step 23.4; *)
(* DirCacheFS::Link of a file Tmpfile made). To D the second is a create  *)
(* too: a new object appears under a name that did not exist; the only    *)
(* difference is that the code knows which object, so its phase 3 needs  *)
(* no probe (backing::RecordNewLink links the name to the file's row).    *)

\* Phase 1 (cache::BeginCreate): the name unknown, D's attributes unknown
\* (not with BugCreateKeepsParentAttrs), D dirty. Then OpenNode(D) and the
\* create syscall. (F818: unless a listing holds new mutations of D back:
\* BlockBehindListing, as every mutation of D at its phase 1.)
C1From(p, r) ==
    /\ IF MustWaitForListing(r) THEN BlockBehindListing(p, r)
       ELSE /\ BeginMutation({r.n}, ~BugCreateKeepsParentAttrs)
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
                   THEN [ps[p] EXCEPT !.pc = "C_rec", !.rdObj = Obj(stamp),
                                      !.eff = "ok"]
                   ELSE [ps[p] EXCEPT !.pc = "C_probe", !.eff = "ok"],
                   [bCur EXCEPT !.names = [@ EXCEPT ![n] = Obj(stamp)],
                               !.ver = stamp])
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "C_fail",
                                             !.eff = "EEXIST"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* Phase 3, backing::RecordNewChild: probe the new name.
CProbe(p) ==
    /\ At(p, "C_probe")
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "C_rec",
                                     !.rdObj = bCur.names[ps[p].n]])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 3: record the dentry if the mutation still Owns(D), in one
\* transaction; then Mutation::End; then RefreshAttrsFromFd(D) as a fill
\* (BeginFill, statx). A probe that found nothing (the name vanished)
\* fails RecordNewChild: End, and the error is replied.
CRec(p) ==
    /\ At(p, "C_rec")
    /\ LET r == ps[p]
           n == r.n
           o == r.rdObj
       IN IF o = NoObj
          THEN UnchangedDB /\ EndMutation(TRUE)
               /\ Reply(p, r, Rep("ENOENT", {}))
          ELSE /\ Commit(Restore(r, IF Owns(r)
                                    THEN [dbCur EXCEPT !.dent[n] = o]
                                    ELSE dbCur), FALSE)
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
(* marks D's attributes unknown and D dirty; the syscall changes them;     *)
(* Mutation::End, with no record of its own ("phase 3 is refreshes        *)
(* only"); then a refresh, as a fill. The model's attribute change never  *)
(* fails (a trace with a failed one is cut there).                         *)

\* Phase 1 (cache::BeginAttrChange, BeginXattrChange): D's attributes
\* unknown, D dirty. Then the interruption point and the syscall.
A1From(p, r) ==
    /\ IF MustWaitForListing(r) THEN BlockBehindListing(p, r)
       ELSE /\ BeginMutation({}, TRUE)
            /\ Syscall(p, InFlight(r, "A_sys"))
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 2: chmod/utimensat/setxattr/ioctl...: D's attributes change.
ASys(p) ==
    /\ At(p, "A_sys")
    /\ stamp' = stamp + 1
    /\ MutSyscall(p, [ps[p] EXCEPT !.pc = "A3", !.eff = "ok"],
                   [bCur EXCEPT !.ver = stamp])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* The end of an attribute change: Mutation::End (known_bugs/
\* attr_change_end_skipped overrides it with AttrChangeEndSkipped).
AttrChangeEnd == EndMutation(FALSE)
\* Not the code: an attribute change that never Ends (8.2's mutation
\* survivors: a deleted Mutation::End after copy_file_range, fallocate,
\* setattr), its guard left raised.
AttrChangeEndSkipped == UNCHANGED <<seq, inflight, eseq, nseq, durableD, ge,
                                    fm>>

\* Mutation::End, then the refresh (RefreshAttrs, RefreshAttrsFromFd): its
\* fill snapshot, taken right after the End, then OpenNode and statx.
A3(p) ==
    /\ At(p, "A3")
    /\ AttrChangeEnd
    /\ Syscall(p, [ps[p] EXCEPT !.pc = "A_stat", !.snap = seq', !.mseq = 0])
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>

(* Unlink and Rmdir (DirCacheFS::RemoveChild). *)

\* After resolving the name: ENOENT, or phase 1 (cache::BeginRemove: the
\* name and D's attributes unknown, D dirty), then the unlinkat syscall.
\* The code's phase 1 cannot refuse: with the kernel's lock no change of
\* D's entries overlaps the resolve (Phase1Verifies, NotRefusedUnderTheLock).
\* Without the lock, where Phase1Verifies fails, Phase1Refusal: the request
\* writes nothing, waits at `wait` (U_wait, R_wait) until no change of D's
\* entries is in flight, and resolves again (Retry), without bound
\* (docs/design.md, "waiting or ... retrying without bound"; WaitToRetry,
\* dcfs_ns_reads.tla). The code has no such path, relying on the lock: it
\* is what a multi-threaded dcfs must implement, by a retry or a wait that
\* blocks the overlapping change. known_bugs/rename_reply_eagain and
\* unlink_reply_eagain override it with ReplyEagain (dcfs_ns_reads.tla),
\* the model before P6-S1: EAGAIN, which docs/design.md forbids.
Phase1Refusal(p, r, wait) == WaitToRetry(p, r, wait)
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
\* (F818: a phase 1 that verifies waits first if a listing holds new
\* mutations of D back, BlockBehindListing, and verifies again after.)
U1From(p, r) ==
    /\ IF r.res.k = "neg"
       THEN /\ Reply(p, r, Rep("ENOENT", {r.res}))
            /\ UnchangedDB /\ UnchangedGuards
       ELSE IF Phase1Verifies(r)
       THEN IF MustWaitForListing(r) THEN BlockBehindListing(p, r)
            ELSE /\ BeginMutation({r.n}, TRUE)
                 /\ Syscall(p, [InFlight(r, "U_sys") EXCEPT !.rsnap = 0])
       ELSE /\ UnchangedDB /\ UnchangedGuards
            /\ Phase1Refusal(p, r, "U_wait")
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>
U1(p) == At(p, "U1") /\ U1From(p, ps[p])

\* Phase 2: unlinkat(D, name): ENOENT if the name is gone.
USys(p) ==
    /\ At(p, "U_sys")
    /\ LET n == ps[p].n IN
       IF bCur.names[n] # NoObj
       THEN /\ stamp' = stamp + 1
            /\ MutSyscall(p, [ps[p] EXCEPT !.pc = "U3", !.eff = "ok"],
                           [bCur EXCEPT !.names = [@ EXCEPT ![n] = NoObj],
                                       !.ver = stamp])
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "U_fail",
                                             !.eff = "ENOENT"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* Phase 3: the name absent (SetNegative) if Owns(D); End; RefreshAttrs(D)
\* as a fill (BeginFill, then OpenNode and statx).
U3(p) ==
    /\ At(p, "U3")
    /\ LET r == ps[p] IN
       /\ Commit(Restore(r, IF Owns(r)
                            THEN [dbCur EXCEPT !.dent[r.n] = Absent]
                            ELSE dbCur), FALSE)
       /\ EndMutation(TRUE)
       /\ Syscall(p, [r EXCEPT !.pc = "U_stat", !.snap = seq + 1, !.mseq = 0,
                               !.was = FALSE])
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
\* Phase1Refusal where Phase1Verifies fails; and as in U1, a wait for a
\* listing first (BlockBehindListing).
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
R1From(p, r) ==
    /\ IF r.fl = "exchange" /\ r.res.k = "neg"
       THEN /\ Reply(p, r, Rep("ENOENT", {r.res}))
            /\ UnchangedDB /\ UnchangedGuards
       ELSE IF BugRenameStaleSource \/ Phase1Verifies(r)
       THEN IF MustWaitForListing(r) THEN BlockBehindListing(p, r)
            ELSE /\ BeginWith(RenameMarks(r, dbCur), {r.n, r.m})
                 /\ Syscall(p, [InFlight(r, "R_sys") EXCEPT
                                  !.rsnap = 0,
                                  !.dst = IF r.fl = "exchange" THEN r.res.o
                                          ELSE NoObj])
       ELSE /\ UnchangedDB /\ UnchangedGuards
            /\ Phase1Refusal(p, r, "R_wait")
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>
R1(p) == At(p, "R1") /\ R1From(p, ps[p])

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
             /\ MutSyscall(p, [r EXCEPT !.pc = "R3", !.eff = "ok"],
                   [bCur EXCEPT !.names = RenamedNames(@, r.n, r.m, r.fl),
                               !.ver = stamp,
                               !.ever = IF Cross(r) THEN stamp ELSE @])
          \/ fails # None /\ Failed(fails)
          \/ RenameCanRefuse /\ Failed("EREFUSED")
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* Phase 3, one transaction: m -> the source (resolved before phase 1, and
\* verified by it) if the mutation Owns m's directory, n absent (for a
\* whiteout WhiteoutEntry: unknown), or for an exchange n -> the
\* destination, if it Owns n's (each directory's test of its own guard,
\* R3Owns: D's or E's). End; RefreshAfterRename's RefreshAttrs(D) as a fill.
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
       /\ Commit(Restore(r, d2), FALSE)
       /\ EndMutationOf(r, TRUE)
       /\ Syscall(p, [r EXCEPT !.pc = "R_stat", !.snap = seq + 1, !.mseq = 0,
                               !.emseq = 0, !.src = NoObj, !.dst = NoObj,
                               !.was = FALSE])
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 3's transaction fails after the rename's syscall (a full cache
\* disk; audit-races F7, rename.sh's phase3-failure-still-succeeds):
\* nothing is committed, the names stay unknown, Mutation::End, and the
\* refresh and the reply (0) as after R3. Phase3CanFail enables it, and a
\* create's (FCRecFailed): off but in the configurations of step 23.11 and
\* the rename configurations.
Phase3CanFail == FALSE
R3Failed(p) ==
    /\ Phase3CanFail /\ At(p, "R3")
    /\ EndMutationOf(ps[p], TRUE)
    /\ Syscall(p, [ps[p] EXCEPT !.pc = "R_stat", !.snap = seq + 1, !.mseq = 0,
                                !.emseq = 0, !.src = NoObj, !.dst = NoObj,
                                !.was = FALSE])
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
               THEN Commit([dbCur EXCEPT !.attrValid = TRUE, !.attr = r.rdVer],
                           FALSE)
               ELSE UnchangedDB
            /\ Syscall(p, [r EXCEPT !.pc = "RE_stat", !.snap = ge.seq])
            /\ UnchangedBacking /\ UnchangedGuards
            /\ UNCHANGED <<servedWrong, stamp>>
       ELSE FillAttrsAndReply(p, "R_fill")
\* A statx of E.
REStat(p) ==
    /\ At(p, "RE_stat")
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "RE_fill", !.rdVer = bCur.ever])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
\* backing::FillAttrs(E) if CanFillE (known_bugs/rename_e_fill_unguarded
\* overrides it), then the reply.
EFillAllowed(s) == CanFillE(s)
REFill(p) ==
    /\ At(p, "RE_fill")
    /\ IF EFillAllowed(ps[p].snap)
       THEN Commit([dbCur EXCEPT !.eattrValid = TRUE, !.eattr = ps[p].rdVer],
                   FALSE)
       ELSE UnchangedDB
    /\ Reply(p, ps[p], Rep("ok", {}))
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED <<servedWrong, stamp>>

\* After a failed rename re-resolved n: re-resolve m too.
RFail2(p) ==
    /\ At(p, "R_fail2")
    /\ Then(p, [ps[p] EXCEPT !.pc = "LK", !.lk = ps[p].m, !.cont = "Reply",
                             !.res = NoRes, !.src = NoObj, !.dst = NoObj])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

=============================================================================
