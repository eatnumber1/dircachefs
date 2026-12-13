\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE dcfs_atime -----------------------------
EXTENDS dcfs_interrupt
(***************************************************************************)
(* Access times of a file (step 23.8; docs/design.md, "Access times").     *)
(* F is a regular file: its attributes are a stamp that changes with each *)
(* read through passthrough (its access time; FRead, the kernel's: dcfs   *)
(* never sees it, and the backing filesystem writes it back lazily, so it  *)
(* is durable only after a later syncfs) and each setattr through dcfs    *)
(* (fset). While dcfs holds F's backing descriptor (fm.held > 0) its       *)
(* attributes come from a statx of it, a "held fill", which is always     *)
(* current: at the release (FR_ steps) and for a getattr (FG_). Any      *)
(* F's attributes while it is held marks its row dirty, atime only, and    *)
(* advances its guard (cache::MarkAtimeDirty), so that a sync point that   *)
(* began before keeps the row; so does a cold open, before the kernel can *)
(* read; a sync point keeps the row while F is held. An atime-only row     *)
(* does not drive a sync point (SyncDriven). The F requests interleave     *)
(* with D's and with each other at their syscalls; F has no names, and   *)
(* its guard is its own (FillGuards::touched[F], inflight[F]).            *)
(***************************************************************************)

\* A sync point runs only for a row that is not atime-only (Context::
\* dirty.any): one of D's or E's, or F's mutation row; or for F's
\* atime-only row once it is older than the dirtytime expiry (`expired`:
\* the kernel writes it back by then anyway). (With no row at all the
\* model lets one run, as it always did: it changes nothing then.)
\* Step 25.28f: F's row drives a point only if some choice of the point's
\* steps covers it (HasWork, PointSteps): "keep" on arm A, and on arm C a
\* row with a write in it and no flushoncommit, leave it to a client's
\* sync, and a point run for it alone would clear nothing
\* (PeriodicPointHasWork).
SyncDriven == PointSteps("sync") # {}

\* The prune of the fill guards (Touch, at FillGuards::max_touched
\* entries), by a guard event of some inode the model does not hold, under
\* no lock of D's: `touched` cleared and the floor raised, so every
\* snapshot taken before is stale (CanFill, CanFillF) and no mutation in
\* flight Owns D any more (Mutation::Owns finds no `touched` entry).
Prune ==
    /\ "prune" \in Requests /\ mode = "up" /\ running = None
    /\ muts < MaxMutations
    /\ muts' = muts + 1
    /\ seq' = seq + 1 /\ fm' = [fm EXCEPT !.seq = @ + 1]
    /\ ge' = IF ENames = {} THEN ge ELSE [ge EXCEPT !.seq = @ + 1]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, inflight, eseq,
                   durableD, running, ps, servedWrong, stamp, crashes>>

\* Time passes: F's atime-only row reaches the dirtytime expiry.
AtimeExpiry ==
    /\ mode = "up" /\ running = None
    /\ dbCur.fDirty = "atime" /\ ~fm.expired
    /\ fm' = [fm EXCEPT !.expired = TRUE]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, ge, running, ps, servedWrong, stamp, muts,
                   crashes>>

\* cache::CanFill for F.
CanFillF(s) == fm.inflight = 0 /\ fm.seq <= s

\* F's row marked dirty, atime only (a mutation's row stays one).
AtimeDirty(d) == IF d.fDirty = "no" THEN "atime" ELSE d.fDirty

\* Serving F's attributes from the cache: wrong if ahead of the backing
\* filesystem, or behind it with no power loss to explain it.
ServeF(v) ==
    servedWrong' = (servedWrong \/ v > bCur.f \/ v < bCur.fs \/ ~bCur.fn
                                \/ (v # bCur.f /\ ~fm.lost))

UnchangedD == UNCHANGED <<seq, inflight, eseq, durableD, ge>>

\* An F request (slot state r) replies. Its answer (F's attributes) is not
\* one of the reply ghost's (ReplyObservable checks D's); ServeF and
\* FileExact check what F's attributes are served as.
FReply(p, r) == Reply(p, r, Rep(IF r.eff = None THEN "ok" ELSE r.eff, {}))

\* DirCacheFS::Open of F. A cold one (dcfs holds nothing) marks F's row
\* dirty, atime only, at normal durability, before the reply: from then on
\* the kernel may read. It records nothing, so it does not touch F's guard
\* (GuardTouch::kNone: a sync point keeps an open file's row anyway). The
\* reopen by handle is no step of its own here (nothing reads its result).
\* OpenMark is that mark; known_bugs/atime_open_not_dirty overrides it.
\* (OpenMarkCode, HeldFillMarkCode and FillFCode are the code's, apart so
\* that spinup.tla can choose between them and another design.)
OpenMarkCode ==
    /\ Commit([dbCur EXCEPT !.fDirty = AtimeDirty(dbCur)], FALSE)
    /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1]
OpenMark == OpenMarkCode
FOpen(p, r) ==
    /\ IF fm.held = 0
       THEN OpenMark
       ELSE UnchangedDB /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1]
    /\ FReply(p, r)
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

\* A read through one of the kernel's open files of F (passthrough): the
\* backing filesystem stamps F's access time, in memory.
FRead ==
    /\ mode = "up" /\ running = None /\ fm.opens > 0 /\ muts < MaxMutations
    /\ BWrite([bCur EXCEPT !.f = stamp])
    /\ stamp' = stamp + 1 /\ muts' = muts + 1
    /\ UNCHANGED <<dbCur, dbOpts, mode, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, fm, crashes>>

\* backing::FillHeldAttrs, given what its statx read (r.rdVer, its snapshot
\* r.fsnap): nothing if the row has exactly that; else, in one transaction,
\* the attributes if CanFill(F) (else unknown), and the row dirty, atime
\* only; F's guard advances (also with a mutation in flight: its phase 3
\* must not record what it read before the reads seen here). `held` is
\* what the step does to fm.held (a release ends a hold). HeldFillMark is
\* the record; known_bugs/atime_held_fill_not_dirty overrides it.
HeldFillMarkCode(r, ok) ==
    /\ Commit([FAttrs(dbCur, r, ok) EXCEPT !.fDirty = AtimeDirty(dbCur)],
              FALSE)
    /\ fm' = [fm EXCEPT !.held = @ - r.frel, !.seq = @ + 1, !.lost = FALSE]
HeldFillMark(r, ok) == HeldFillMarkCode(r, ok)
HeldFill(r) ==
    IF ~r.rdBad /\ dbCur.fValid /\ dbCur.fAttr = r.rdVer
    THEN UnchangedDB /\ fm' = [fm EXCEPT !.held = @ - r.frel]
    ELSE HeldFillMark(r, CanFillF(r.fsnap) /\ TimeRecordable(r))

\* backing::FillAttrs of F (a refresh by handle): if CanFill(F), the
\* attributes; if F is held then (Context::open_files), also the row dirty,
\* atime only, and F's guard advanced (cache::UpdateAttr's MarkIfOpen).
FillFCode(r) ==
    IF CanFillF(r.fsnap)
    THEN /\ Commit([FAttrs(dbCur, r, TimeRecordable(r))
                        EXCEPT !.fDirty = IF fm.held > 0
                                          THEN AtimeDirty(dbCur)
                                          ELSE dbCur.fDirty], FALSE)
         /\ fm' = [fm EXCEPT !.seq = IF fm.held > 0 THEN @ + 1 ELSE @,
                             !.lost = FALSE]
    ELSE UnchangedDB /\ UNCHANGED fm
FillF(r) == FillFCode(r)

\* A statx of F (the label says for which step): the stamp, and F's
\* snapshot (taken in the same step: see the abstractions).
FStat(p, label, next) ==
    /\ At(p, label)
    /\ \E bad \in BadTimeChoices :
         AfterSyscall(p, [ps[p] EXCEPT !.pc = next, !.rdVer = bCur.f,
                                       !.fsnap = fm.seq, !.rdBad = bad])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* DirCacheFS::Release of F (one open): the kernel's file is gone; the held
\* fill, through the descriptor dcfs still holds; then the hold ends.
FReleaseFrom(p, r) ==
    /\ fm' = [fm EXCEPT !.opens = @ - 1]
    /\ Syscall(p, [r EXCEPT !.pc = "FR_stat", !.frel = 1])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedD
    /\ UNCHANGED <<servedWrong, stamp>>
FRFill(p) ==
    /\ At(p, "FR_fill")
    /\ HeldFill(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

\* DirCacheFS::Getattr of F: while held, a held fill, answered from its
\* statx; else from the cache if valid; else a refresh by handle (a fill).
FGetattrFrom(p, r) ==
    /\ IF fm.held > 0
       THEN NoServe /\ Syscall(p, [r EXCEPT !.pc = "FG_stat"])
       ELSE IF dbCur.fValid
       THEN ServeF(dbCur.fAttr) /\ FReply(p, r)
       ELSE NoServe /\ Syscall(p, [r EXCEPT !.pc = "FG_rstat"])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp
FGFill(p) ==
    /\ At(p, "FG_fill")
    /\ HeldFill(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>
FGRFill(p) ==
    /\ At(p, "FG_rfill")
    /\ FillF(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

\* DirCacheFS::Setattr of F (utimensat through dcfs, say): phase 1 (F's
\* attributes unknown, its row a mutation's, committed kSync unless F is
\* durably dirty), the syscall, F's statx with the mutation in flight
\* (FS_pstat), then phase 3: F's attributes if the mutation still Owns F
\* (FAttrsOwned: no held fill or other mutation of F since phase 1, its
\* snapshot `fsnap` taken there) and Mutation::End, in one step.
\* (RefreshAfterEnd: the syscall, Mutation::End, then the refresh by
\* handle as an ordinary fill.)
\* (Step 23.11: F counts as durably dirty also from its born-dirty create
\* on, fm.durable; FSetSync is the rule, which
\* known_bugs/borndirty_trusts_any_row overrides.)
\* (Step 25.28f: an fset is a write or a setattr, `w`, as FSetWrites
\* allows. Phase 1 of a write, BeginWriting, sets the row's written bit,
\* whether or not it commits kSync: a sync point's commit on arm C covers
\* a written row only with flushoncommit (CommitCoversF).
\* FSetMarksWritten is the rule; known_bugs/sync_written_bit_slow_path
\* overrides it.)
FSetSync == ~fm.durable
FSetMarksWritten(w, sync) == w
FSetFrom(p, r) ==
    /\ \E w \in FSetWrites :
         LET sync == FSetSync
             mark == FSetMarksWritten(w, sync)
         IN /\ Commit([dbCur EXCEPT !.fValid = FALSE, !.fAttr = 0,
                                    !.fDirty = "mut",
                                    !.fWritten = @ \/ mark],
                      sync)
            /\ fm' = [fm EXCEPT !.durable = @ \/ sync, !.seq = @ + 1,
                                !.inflight = @ + 1, !.lost = FALSE]
            /\ Syscall(p, [r EXCEPT !.pc = "FS_sys", !.wr = w,
                                    !.fsnap = fm.seq + 1])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>
FSSys(p) ==
    /\ At(p, "FS_sys")
    /\ BWrite([bCur EXCEPT !.f = stamp, !.fs = stamp,
                           !.fw = IF ps[p].wr THEN stamp ELSE @])
    /\ stamp' = stamp + 1
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = IF RefreshInPhase3 THEN "FS_pstat"
                                            ELSE "FS_end",
                                     !.wr = FALSE])
    /\ fm' = Written(fm)
    /\ UnchangedDB /\ UnchangedD /\ UNCHANGED servedWrong
\* F's statx in phase 3 (RefreshInPhase3): its stamp, keeping the slot's
\* snapshot from phase 1.
FSPStat(p) ==
    /\ At(p, "FS_pstat")
    /\ \E bad \in BadTimeChoices :
         AfterSyscall(p, [ps[p] EXCEPT !.pc = "FS_end", !.rdVer = bCur.f,
                                       !.rdBad = bad])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
\* Mutation::Owns for F: no other guard event of F since phase 1.
FAttrsOwned(r) == fm.inflight = 1 /\ fm.seq = r.fsnap
\* Phase 3 (RefreshInPhase3): F's attributes if FAttrsOwned (the row stays
\* a mutation's: a recorded statx of F while it is held marks it dirty,
\* atime only, which a mutation's row already is), Mutation::End, the
\* reply. (RefreshAfterEnd: Mutation::End, then the refresh by handle.)
FSEnd(p) ==
    /\ At(p, "FS_end")
    /\ LET r == ps[p] IN
       IF RefreshInPhase3
       THEN /\ IF FAttrsOwned(r)
               THEN /\ Commit([FAttrs(dbCur, r, TimeRecordable(r))
                                   EXCEPT !.fDirty = IF fm.held > 0
                                                     THEN AtimeDirty(dbCur)
                                                     ELSE dbCur.fDirty],
                               FALSE)
                    /\ fm' = [fm EXCEPT !.seq = @ + 1, !.inflight = @ - 1,
                                        !.lost = FALSE]
               ELSE UnchangedDB /\ FEndMutation
            /\ UNCHANGED <<seq, inflight, eseq, durableD, ge>>
            /\ FReply(p, r)
       ELSE /\ FEndMutation
            /\ Syscall(p, [r EXCEPT !.pc = "FS_stat"])
            /\ UnchangedDB
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>
FSFill(p) ==
    /\ At(p, "FS_fill")
    /\ FillF(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

=============================================================================
