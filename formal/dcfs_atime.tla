\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE dcfs_atime -----------------------------
EXTENDS dcfs_interrupt
(***************************************************************************)
(* Access times of a file (step 23.8; docs/design.md, "Access times").     *)
(* F is a regular file: its attributes are a stamp that changes with each *)
(* read through passthrough (its access time; FRead, the kernel's: dcfs   *)
(* never sees it, and the backing filesystem writes it back lazily, so it  *)
(* is durable only after a later syncfs) and each setattr through dcfs    *)
(* (fset). Unknown on read (russ, 2026-12-19): a cold open makes F's      *)
(* attributes unknown before the kernel can read (OpenMark), and while    *)
(* dcfs holds F's backing descriptor (fm.held > 0) nothing records them   *)
(* (FAttrs): a getattr is answered from a statx of the descriptor (FG_),   *)
(* which is always current. The last release (FR_ steps) records what its *)
(* statx read: clean if it is what the open found current (ReleaseClean), *)
(* else with the row dirty, atime only, and F's guard advanced            *)
(* (MarkAtimeDirty), so that a sync point that began before keeps the     *)
(* row. A sync point clears an open F's row like any other: its           *)
(* attributes are unknown. An atime-only row does not drive a sync point  *)
(* (SyncDriven). The F requests interleave with D's and with each other   *)
(* at their syscalls; F has no names, and its guard is its own            *)
(* (FillGuards::touched[F], inflight[F]).                                 *)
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
                   durableD, running, ps, servedWrong, stamp, crashes, bStop>>

\* Time passes: F's atime-only row reaches the dirtytime expiry.
AtimeExpiry ==
    /\ mode = "up" /\ running = None
    /\ dbCur.fDirty = "atime" /\ ~fm.expired
    /\ fm' = [fm EXCEPT !.expired = TRUE]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, ge, running, ps, servedWrong, stamp, muts,
                   crashes, bStop>>

\* CanFill for F.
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

\* DirCacheFS::Open of F. A cold one (dcfs holds nothing) makes F's
\* attributes unknown, at normal durability, before the reply: from then
\* on the kernel may read, and a crash leaves them unknown. In the same
\* transaction it writes F's held_inodes row (fHeldMark), with a copy of
\* what the attributes were if they were current (fKnown), for the last
\* release's ReleaseClean and for a start's late close (dcfs_steps.tla,
\* LateClose) after a crash that ended the open unseen. It marks nothing
\* dirty and does not touch F's guard: a fill in flight that read F
\* before records nothing while F is held (FAttrs), and the last
\* release's record touches it unless it is clean. The reopen by handle
\* is no step of its own here (nothing reads its result). OpenMark is
\* that mark; known_bugs/atime_open_keeps_attrs overrides it.
OpenMarkCode ==
    /\ Commit([dbCur EXCEPT !.fValid = FALSE, !.fAttr = 0, !.fattrBad = FALSE,
                            !.fHeldMark = TRUE,
                            !.fKnown = IF dbCur.fValid THEN {dbCur.fAttr}
                                       ELSE {}], FALSE)
    /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1]
OpenMark == OpenMarkCode
\* The last writer's release while a read-only open keeps F held (a
\* writable open's): from then on F's row may be
\* cleared by a sync point while F is held for reading, so it writes F's
\* held_inodes row (with no known attributes, the writes having moved
\* them), for the start's late close after a crash. Only then: before,
\* the row is a mutation's; after a last release, the hold is over.
\* known_bugs/held_mark_writer_leaves_unmarked takes it away.
WriterLeavesMarkCode(leaves) ==
    IF leaves /\ dbCur.fRow /\ ~dbCur.fHeldMark
    THEN Commit([dbCur EXCEPT !.fHeldMark = TRUE, !.fKnown = {}], FALSE)
    ELSE UnchangedDB
WriterLeavesMark(leaves) == WriterLeavesMarkCode(leaves)
\* A warm open (dcfs holds F already) commits nothing, unless no writer
\* holds F and F's held_inodes row is missing: then the hold it joins is
\* one whose last release is in flight (in the code, only once requests
\* interleave), and it writes the row (with no known attributes), as a
\* writer leaving does (WriterLeavesMark).
\* (A removed F has no row: its open commits nothing, cold or warm, and
\* only counts; "Removed F and the relink", below.)
FOpen(p, r) ==
    /\ IF fm.held = 0 /\ ~fm.rm
       THEN OpenMark
       ELSE /\ WriterLeavesMark(fm.writers = 0)
            /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1]
    /\ FReply(p, r)
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

\* A read through one of the kernel's open files of F (passthrough): the
\* backing filesystem stamps F's access time, in memory. (A read through
\* a dead mount's open, in any mode: dcfs_steps.tla, DeadRead.)
\* (RelinkChg: the reach witnesses' ghost, a read or write of F after the
\* first relink and before a second retirement; constant without
\* "fretire".)
RelinkChg(f) == IF f.rt = 1 /\ ~f.rm THEN [f EXCEPT !.chg = TRUE] ELSE f
FRead ==
    /\ mode = "up" /\ running = None /\ fm.opens > 0
    /\ muts < MaxMutations
    /\ BWrite([bCur EXCEPT !.f = stamp])
    /\ stamp' = stamp + 1 /\ muts' = muts + 1
    /\ fm' = RelinkChg(fm)
    /\ UNCHANGED <<dbCur, dbOpts, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, crashes, bStop>>

\* The last release's record (FillReleasedAttrs), given what its statx
\* read (r.rdVer, its snapshot r.fsnap), as it ends the hold:
\* - clean, in one transaction with no dirty mark and no guard event, if
\*   CanFill(F), no other hold began meanwhile (LastHold), and the statx
\*   is what the cold open found current
\*   (ReleaseClean: nothing changed while F was held, so the row is what
\*   it was, durable or dirty for its own reason);
\* - else, in one transaction, the attributes if CanFill(F) (else
\*   unknown), and the row dirty, atime only; F's guard advances (also
\*   with a mutation in flight: its phase 3 must not record what it read
\*   before the reads seen here); kept unknown if another hold began
\*   (LastHold). HeldFillMark is that record;
\*   known_bugs/atime_held_fill_no_touch overrides it.
\*   While a dead connection's hold is kept (fm.dheld) the guard does not
\*   advance: nothing records F's attributes as current then (FAttrs,
\*   HeldUnknown), a sync point keeps F's row (dcfs_sync.tla,
\*   SyncKeepsWriting), and the hold ends only where no snapshot taken
\*   during it can record afterwards: DeadGone advances the guard
\*   (dcfs_steps.tla); a stop clears dheld (BeginShutdown) only once every
\*   request is idle (BeginShutdown) and then resets memory (StopFlag); a
\*   crash or a power loss resets fm to NoF and every slot; and no request
\*   step runs outside mode "up". So no reader sees the touch. With it,
\*   each open and release during a dead hold advanced the clock without
\*   end (nothing forces DeadGone), and the configurations that keep the
\*   clock raw (view_bisect/*.cfg) never finished. MC_atime.cfg's distinct
\*   count was measured the same without it (2,365,569, 2026-12-20); the
\*   View alone does not show that (FSnapView, MC.tla, tells a snapshot
\*   equal to the clock from one behind it).
\* ReleaseClean is the test; known_bugs/atime_release_always_clean
\* overrides it. (A writable release is a release too: a writable open
\* clears fKnown, FOpenW.) The record that ends the hold deletes F's
\* held_inodes row in its transaction (EndHeld).
\* CloseRow and CloseClean are the record and the test on a row and a
\* statx's stamp: the start's late close (dcfs_steps.tla, LateClose)
\* uses them too, so that it records what the close would have.
LastHold == fm.held = 1 /\ ~fm.dheld
EndHeld(d) == [d EXCEPT !.fHeldMark = FALSE, !.fKnown = {}]
CloseClean(d, v) == v \in d.fKnown
CloseRow(d, v, ok, clean) ==
    LET rec == [d EXCEPT !.fValid = ok, !.fAttr = IF ok THEN v ELSE 0,
                         !.fattrBad = FALSE]
    IN EndHeld(IF clean THEN rec
               ELSE [rec EXCEPT !.fDirty = AtimeDirty(d)])
HeldFillMarkCode(r, ok) ==
    /\ Commit(IF LastHold
              THEN [CloseRow(dbCur, r.rdVer, ok, FALSE)
                       EXCEPT !.fattrBad = ok /\ r.rdBad]
              ELSE [FRecord(dbCur, r, FALSE)
                       EXCEPT !.fDirty = AtimeDirty(dbCur)], FALSE)
    /\ fm' = [fm EXCEPT !.held = @ - 1,
                        !.seq = IF fm.dheld THEN @ ELSE @ + 1,
                        !.lost = IF LastHold THEN FALSE ELSE @]
HeldFillMark(r, ok) == HeldFillMarkCode(r, ok)
ReleaseCleanCode(r) ==
    /\ CanFillF(r.fsnap) /\ ~r.rdBad /\ LastHold
    /\ CloseClean(dbCur, r.rdVer)
ReleaseClean(r) == ReleaseCleanCode(r)
HeldFill(r) ==
    IF ReleaseClean(r)
    THEN /\ Commit(CloseRow(dbCur, r.rdVer, TRUE, TRUE), FALSE)
         /\ fm' = [fm EXCEPT !.held = @ - 1, !.lost = FALSE]
    ELSE HeldFillMark(r, CanFillF(r.fsnap) /\ TimeRecordable(r))

\* A getattr's read of F while dcfs holds it (DirCacheFS::FreshAttr,
\* ReadAttrsFromFd through the shared descriptor): the reply is the
\* statx, and nothing is recorded.
HeldRead(r) == UnchangedDB /\ UNCHANGED fm

\* FillAttrs of F (a refresh by handle): if CanFill(F), the attributes,
\* kept unknown while F is held (FAttrs, WriteAttrs).
\* known_bugs/atime_fill_while_held overrides it.
FillFCode(r) ==
    IF CanFillF(r.fsnap)
    THEN /\ Commit(FAttrs(dbCur, r, TimeRecordable(r)), FALSE)
         /\ fm' = [fm EXCEPT !.lost = IF fm.held = 0 THEN FALSE ELSE @]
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

\* DirCacheFS::Release of F (one open): the kernel's file is gone. One that
\* leaves another of the kernel's files of F open only drops its part of
\* the hold (BackingFile::refs) and replies; the last one reads F through
\* the descriptor dcfs holds, with no kernel file left to read (FR_stat),
\* then ends the hold and records in one step (HeldFill; the code leaves
\* open_files_held_ and records with nothing between). An open that comes
\* between (another hold: in the code only once requests interleave) makes
\* the record keep F's attributes unknown and mark the row (LastHold).
\* (Writable opens, below: the release of a writable one, `w`, also ends
\* its writes; the last such is EndWriting, EndWrites's guard event,
\* before the held fill, so that a fill that read while F was written
\* cannot record after it.)
\* (The release of a removed F records nothing, the last one included: it
\* has no row, Release's RecordHeldAttrs and NoteReleased skip it.)
FReleaseFrom(p, r) ==
    /\ \E w \in BOOLEAN :
         /\ IF w THEN fm.writers > 0 ELSE fm.opens > fm.writers
         /\ fm' = [fm EXCEPT !.opens = @ - 1,
                             !.held = IF fm.opens > 1 \/ fm.rm THEN @ - 1
                                      ELSE @,
                             !.writers = IF w THEN @ - 1 ELSE @,
                             !.seq = IF w /\ fm.writers = 1 THEN @ + 1 ELSE @]
         /\ WriterLeavesMark(w /\ fm.writers = 1 /\ fm.opens > 1)
    /\ IF fm.opens > 1 \/ fm.rm
       THEN FReply(p, r)
       ELSE Syscall(p, [r EXCEPT !.pc = "FR_stat"])
    /\ UnchangedBacking /\ UnchangedD
    /\ UNCHANGED <<servedWrong, stamp>>
FRFill(p) ==
    /\ At(p, "FR_fill")
    /\ HeldFill(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

\* DirCacheFS::Getattr of F: from the cache if valid (never while F is
\* held: WritableOpenUnknown, HeldUnknown); else while F is open for
\* writing a read of the shared descriptor that records nothing ("Writable
\* opens", below), while held only for reading the same (FG_stat,
\* HeldRead), else a refresh by handle (a fill).
FGetattrFrom(p, r) ==
    /\ IF dbCur.fValid
       THEN ServeF(dbCur.fAttr) /\ FReply(p, r)
       ELSE IF fm.writers > 0
       THEN NoServe /\ Syscall(p, [r EXCEPT !.pc = "FG_wstat"])
       ELSE IF fm.held > 0
       THEN NoServe /\ Syscall(p, [r EXCEPT !.pc = "FG_stat"])
       ELSE NoServe /\ Syscall(p, [r EXCEPT !.pc = "FG_rstat"])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp
FGFill(p) ==
    /\ At(p, "FG_fill")
    /\ HeldRead(ps[p])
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
\* (Step 23.11: F counts as durably dirty also from its born-dirty create
\* on, fm.durable; FSetSync is the rule, which
\* known_bugs/borndirty_trusts_any_row overrides.)
\* (Step 25.28f: an fset is a write or a setattr, `w`, as FSetWrites
\* allows. Phase 1 of a write, BeginWriting, sets the row's written bit,
\* whether or not it commits kSync: a sync point's commit on arm C covers
\* a written row only with flushoncommit (CommitCoversF).
\* FSetMarksWritten is the rule; known_bugs/sync_written_bit_slow_path
\* overrides it.)
\* (The capability: phase 1 forgets F's security.capability unless the
\* row holds it absent, CapPhase1; "The capability xattr", below.)
CapPhase1Code(c) == IF c = "absent" THEN "absent" ELSE "unknown"
CapPhase1(c) == CapPhase1Code(c)
FSetSync == ~fm.durable
FSetMarksWritten(w, sync) == w
FSetFrom(p, r) ==
    /\ \E w \in FSetWrites :
         LET sync == FSetSync
             mark == FSetMarksWritten(w, sync)
             cap == CapPhase1(dbCur.fCap)
         IN /\ Commit([dbCur EXCEPT !.fValid = FALSE, !.fAttr = 0,
                                    !.fDirty = "mut",
                                    !.fWritten = @ \/ mark,
                                    !.carried = TouchRow(@, "F"),
                                    !.fCap = cap],
                      sync)
            /\ fm' = [fm EXCEPT !.durable = @ \/ sync, !.seq = @ + 1,
                                !.inflight = @ + 1, !.lost = FALSE]
            /\ Syscall(p, [r EXCEPT !.pc = "FS_sys", !.wr = w,
                                    !.fsnap = fm.seq + 1,
                                    !.capf = ~CapModelled
                                             \/ cap = "unknown"])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>
\* F1555: "fsetcap", a SETXATTR of F's security.capability through dcfs
\* (DirCacheFS::Setxattr): phase 1 forgets the name (BeginXattrChange) and
\* marks F's attributes unknown, the syscall gives F the capability, and
\* phase 3 reads it back (RecordPhase3Xattr, Phase3Cap): FSetFrom's steps
\* from FS_sys on, the slot's `sc` set.
FSetCapFrom(p, r) ==
    /\ LET sync == FSetSync IN
       /\ Commit([dbCur EXCEPT !.fValid = FALSE, !.fAttr = 0,
                               !.fDirty = "mut", !.fCap = "unknown",
                               !.carried = TouchRow(@, "F")],
                 sync)
       /\ fm' = [fm EXCEPT !.durable = @ \/ sync, !.seq = @ + 1,
                           !.inflight = @ + 1, !.lost = FALSE]
       /\ Syscall(p, [r EXCEPT !.pc = "FS_sys", !.wr = FALSE, !.sc = TRUE,
                               !.fsnap = fm.seq + 1, !.capf = TRUE])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>
FSSys(p) ==
    /\ At(p, "FS_sys")
    /\ BWrite([bCur EXCEPT !.f = stamp, !.fs = stamp,
                           !.fw = IF ps[p].wr THEN stamp ELSE @,
                           !.fc = ps[p].sc])
    /\ stamp' = stamp + 1
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "FS_pstat", !.wr = FALSE,
                                     !.sc = FALSE])
    /\ fm' = Written(fm)
    /\ UnchangedDB /\ UnchangedD /\ UNCHANGED servedWrong
\* F's statx in phase 3: its stamp, keeping the slot's
\* snapshot from phase 1.
FSPStat(p) ==
    /\ At(p, "FS_pstat")
    /\ \E bad \in BadTimeChoices :
         AfterSyscall(p, [ps[p] EXCEPT !.pc = "FS_end", !.rdVer = bCur.f,
                                       !.rdBad = bad, !.rdCap = bCur.fc])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
\* Mutation::Owns for F: no other guard event of F since phase 1.
FAttrsOwned(r) == fm.inflight = 1 /\ fm.seq = r.fsnap
\* Phase 3: F's attributes if FAttrsOwned (kept unknown while F is held:
\* FAttrs), and the capability if phase 1 forgot it
\* (`capf`), Mutation::End, the reply. While F is open for writing with
\* the capability held absent, phase 3 records nothing (FSetRecordsNothing:
\* the attributes it would store stay unknown, FAttrs, and nothing else is
\* left to record), and only ends the mutation. (Without CapModelled the
\* capability is taken to be forgotten, `capf`, as the writable open's
\* phase 1 leaves it in the code, so phase 3 always commits there; its
\* record stays as it is.) No version of the skip is unsafe: one that
\* skips more leaves records unknown, which is always safe; the unsafe
\* decision is phase 1 keeping a present record,
\* known_bugs/cap_kept_present_over_truncate.
\* F1555: whether F's security.capability may be recorded: not while F was
\* open at the crash and the dead connection lives (fm.dheld): a dead
\* mount's writer's writes remove it on the backing alone. The getxattr's
\* fill (FXFill), the populate's record (ChildCap) and phase 3's
\* (Phase3Cap) all ask. known_bugs/adopted_cap_recorded overrides it for
\* all three.
CapFillableCode == ~fm.dheld
CapFillable == CapFillableCode
FSetRecordsNothing(r) == fm.writers > 0 /\ ~r.capf
\* The capability phase 3 records, if phase 1 forgot it: what it read
\* back, but not while F was open at the crash and the dead connection
\* lives (CapFillable, F1555; RecordPhase3Xattr). known_bugs/
\* adopted_phase3_cap_recorded overrides it.
Phase3CapCode(r) ==
    IF ~r.capf \/ ~CapModelled THEN dbCur.fCap
    ELSE IF ~CapFillable THEN "unknown"
    ELSE IF r.rdCap THEN "present" ELSE "absent"
Phase3Cap(r) == Phase3CapCode(r)
\* The attributes phase 3 records (FAttrs: kept unknown while F is open
\* for writing). known_bugs/fset_while_writing_records_current overrides
\* it with one that records them current.
FSetAttrs(d, r) == FAttrs(d, r, TimeRecordable(r))
FSEnd(p) ==
    /\ At(p, "FS_end")
    /\ LET r == ps[p] IN
       /\ IF FAttrsOwned(r) /\ ~FSetRecordsNothing(r)
          THEN /\ Commit([FSetAttrs(dbCur, r) EXCEPT !.fCap = Phase3Cap(r)],
                          FALSE)
               /\ fm' = [fm EXCEPT !.seq = @ + 1, !.inflight = @ - 1,
                                   !.lost = FALSE]
          ELSE UnchangedDB /\ FEndMutation
       /\ UNCHANGED <<seq, inflight, eseq, durableD, ge>>
       /\ FReply(p, r)
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* Writable opens (docs/design.md, "Attributes while a file is open for    *)
(* writing"). With passthrough dcfs never sees the writes, so a writable   *)
(* open is phase 1 of them (DirCacheFS::BeginWriting): F's attributes      *)
(* unknown and its row a mutation's, with the written bit, committed kSync *)
(* unless F is durably dirty; a mutation begun and ended at once (one      *)
(* guard event here). F is in Context::open_for_write while `writers` is   *)
(* above 0, and every record of its attributes then keeps them unknown     *)
(* (FAttrs). A getattr reads the shared descriptor and records nothing     *)
(* (WritingFill). The last writable release ends the writes              *)
(* (FReleaseFrom); the last release records them current (HeldFill; in    *)
(* the code, kcache.tla's last FORGET, which this module does not have).   *)
(***************************************************************************)

\* DirCacheFS::Open of F for writing. The kernel's file holds F, as a
\* read-only open's does. It writes no held_inodes row: while a writer
\* holds F its row is a mutation's, which a crash leaves dirty and a sync
\* point keeps (SyncKeepsWriting); WriterLeavesMark writes it if a
\* read-only open keeps the hold after the last writer.
\* (A removed F has no row to mark: BeginWriting puts it in
\* open_for_write_ only. "Removed F and the relink", below.)
FOpenW(p, r) ==
    /\ IF fm.rm
       THEN /\ UnchangedDB
            /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1,
                                !.writers = @ + 1]
       ELSE LET sync == FSetSync IN
            /\ Commit([dbCur EXCEPT !.fValid = FALSE, !.fAttr = 0,
                                    !.fDirty = "mut", !.fWritten = TRUE,
                                    !.carried = TouchRow(@, "F"),
                                    !.fCap = "unknown", !.fKnown = {}],
                      sync)
            /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1,
                                !.writers = @ + 1, !.durable = @ \/ sync,
                                !.seq = @ + 1, !.lost = FALSE]
    /\ FReply(p, r)
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

\* A write through one of the kernel's writable files of F (passthrough):
\* the backing filesystem changes F's attributes and data, in memory; dcfs
\* sees nothing of it.
FPWrite ==
    /\ mode = "up" /\ running = None /\ fm.writers > 0 /\ muts < MaxMutations
    /\ BWrite([bCur EXCEPT !.f = stamp, !.fs = stamp, !.fw = stamp])
    /\ stamp' = stamp + 1 /\ muts' = muts + 1
    /\ fm' = RelinkChg(Written(fm))
    /\ UNCHANGED <<dbCur, dbOpts, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, crashes, bStop>>

\* The getattr's read while F is open for writing (DirCacheFS::FreshAttr,
\* ReadAttrsFromFd): the reply is the statx; the row, unknown
\* since the open's phase 1 and kept so until the last writable release,
\* is not written (WritingFillCode). known_bugs/
\* fgetattr_while_writing_records_current overrides it.
WritingFillCode(r) == UnchangedDB /\ UNCHANGED fm
WritingFill(r) == WritingFillCode(r)
FGWFill(p) ==
    /\ At(p, "FG_wfill")
    /\ WritingFill(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* The capability xattr (docs/design.md, "Side-effect xattrs"). F's        *)
(* security.capability is a record of its own, present, absent or unknown  *)
(* (fCap; the backing's, fc). The ops an fset stands for (a fallocate, a   *)
(* copy_file_range into F, a truncate, a chown) can only remove it, and    *)
(* the model's fset always does, on the backing, with no removal through   *)
(* the mount first: the worst case, an nfsd truncate                       *)
(* (fs/nfsd/vfs.c:__nfsd_setattr, Linux v7.3-rc7: a notify_change with     *)
(* ATTR_SIZE and no ATTR_KILL_PRIV), after which dcfs's ftruncate of the   *)
(* backing file removes it there alone (fs/open.c:do_truncate). So phase 1 *)
(* forgets it unless the row holds it absent (CapPhase1, at FSetFrom;      *)
(* SideEffectXattrs's `removed`), and phase 3 reads it back only if *)
(* phase 1 forgot it: absent stays absent, whatever the op.                *)
(* known_bugs/cap_kept_present_over_truncate keeps a present record too,   *)
(* and CacheNeverWrong (CapOK) finds it. A writable open forgets it        *)
(* (DirCacheFS::BeginWriting, FOpenW); the kernel's passthrough writes     *)
(* leave it alone here: the kernel removes it through the mount first      *)
(* (file_remove_privs of the FUSE file, fs/backing-                        *)
(* file.c:backing_file_write_iter), a REMOVEXATTR of its own, which the    *)
(* model does not issue (it only adds a request that makes the record      *)
(* absent). The last writable release's read-back                          *)
(* (ResolveSideEffectXattrs) is left out too: a fill like fgetcap's, at    *)
(* another moment.                                                         *)
(***************************************************************************)

\* A GETXATTR of F's security.capability (DirCacheFS::Getxattr): from the
\* cache if known, else a read of the backing (FX_stat, with F's snapshot)
\* and a fill (FillXattr) if CanFill(F) (FX_fill).
FCapFrom(p, r) ==
    /\ IF dbCur.fCap # "unknown"
       THEN /\ servedWrong' = (servedWrong
                                \/ (dbCur.fCap = "present") # bCur.fc)
            /\ FReply(p, r)
       ELSE NoServe /\ Syscall(p, [r EXCEPT !.pc = "FX_stat"])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp
FXStat(p) ==
    /\ At(p, "FX_stat")
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "FX_fill", !.rdCap = bCur.fc,
                                     !.fsnap = fm.seq])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
\* (F1555: not while F was open at the crash and the dead connection
\* lives: CapFillable,
\* above.)
FXFill(p) ==
    /\ At(p, "FX_fill")
    /\ LET r == ps[p] IN
       /\ IF CanFillF(r.fsnap) /\ CapFillable
          THEN Commit([dbCur EXCEPT !.fCap = IF r.rdCap THEN "present"
                                             ELSE "absent"], FALSE)
          ELSE UnchangedDB
       /\ FReply(p, r)
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* Removed F and the relink ("fretire", "frelink"). A file whose last      *)
(* link goes keeps its row while dcfs has it open (Release's delete_row,   *)
(* lifetime.tla's AfterSettle); once nothing of dcfs's holds it, the row   *)
(* goes and, if the kernel still holds the nodeid, a removed record        *)
(* answers for it (RetireRemoved, DirCacheFS::removed_; `fm.rm`). The      *)
(* kernel may open it again through /proc/self/fd of an O_PATH descriptor *)
(* (no row: FOpen and FOpenW commit nothing; a release records nothing),   *)
(* read it (FRead moves its access time with no row), and, if it is an     *)
(* O_TMPFILE file no link has named yet (fs/namei.c:vfs_link; kcache.tla,  *)
(* "Removed objects and the relink"), LINK it (DirCacheFS::LinkRemoved,    *)
(* RecordRelinked: its row back, dirty for a mutation, in one transaction  *)
(* at normal durability).                                                  *)
(*                                                                         *)
(* Abstractions: F keeps its name in the model (fn stays TRUE): the        *)
(* removal and the link are changes of a directory's names, which D's     *)
(* mutations and kcache.tla check; here only F's row, its held_inodes row  *)
(* and its access time are at stake. Each is one step, as lifetime.tla's   *)
(* are; F's ctime and link count, which both change, are not modelled (the *)
(* row is gone across the one, and the other's row is a mutation's). The  *)
(* retirement comes with no F request in flight and no dead connection;   *)
(* the configurations with it have no "fcreate" or "flookup" (ASSUME).     *)
(*                                                                         *)
(* The rule (the Code operators): a relinked F is a written file, always   *)
(* (every relinkable object was born with a writable open: kcache.tla), so *)
(* its row comes back unknown, with the written bit (RelinkWrittenBit;    *)
(* step 25.28f's, which the code has no column for yet: it stands for     *)
(* "written since the row was last cleared", which written_ implies), and  *)
(* it has F's held_inodes row exactly when dcfs holds F (RelinkHeldMark),  *)
(* with no copy of the attributes (they were unknown), decided from the   *)
(* holds at the transaction that writes the row: the relink's, a later    *)
(* resolve's after its record failed, or DESTROY's. HeldMarkExact          *)
(* (dcfs.tla) states the held row's half. known_bugs/relink_held_unmarked  *)
(* writes no held row, known_bugs/relink_held_mark_unheld writes one with  *)
(* no hold, known_bugs/relink_destroy_reinstated_current has DESTROY write *)
(* the row current and unmarked: a start after the dead mount's last close *)
(* trusts it.                                                              *)
(***************************************************************************)

\* F's row gone, with every row that hangs off it (its dirty row, its
\* held_inodes row, its xattrs), as the start's probe deletes it
\* (ProbesDone) and RetireRemoved's DeleteRemovedRow does.
RowGone(d) ==
    [d EXCEPT !.fRow = FALSE, !.fValid = FALSE, !.fAttr = 0,
              !.fattrBad = FALSE, !.fDirty = "no", !.fWritten = FALSE,
              !.fCap = "unknown", !.fHeldMark = FALSE, !.fKnown = {},
              !.carried = @ \ {"F"},
              !.fDent = IF @ = "present" THEN "unknown" ELSE @]

\* At most this many retirements in a run: the bound of the retire and
\* relink steps, which do not count against MaxMutations (so that a
\* configuration's reads and writes all fit around a relink).
MaxRetires == 2

\* F's last link went and nothing of dcfs's holds it: its row goes, a
\* removed record answers for it (RetireRemoved). A guard event of F's (the
\* removal's), so that a sync point whose snapshot saw F's row dirty does
\* not clear the relinked one. Two ways (`unlink`):
\* - an unlink of F's last name with nothing of dcfs's holding F: its
\*   phase 1 marks F's attributes unknown and its row dirty, committed kSync
\*   unless F is durably dirty already (metadata_cache.cc:BeginRemove's
\*   MarkAttrsUnknown of the child; RemoveChild), then the row goes at
\*   normal durability (DeleteRemovedRow): a crash may keep the phase-1
\*   row, never an older one but through the fast path, whose premise
\*   (DurableSetSound) has every such image dirty for a mutation;
\* - the last release of an O_TMPFILE file never named (or of a file
\*   unlinked while open, whose unlink's phase 1 came while it was held):
\*   Release retires a row only once a fresh statx says nlink 0, and a row
\*   whose attributes are current has nlink > 0 (Release's delete_row;
\*   WriteAttrs never marks nlink 0 current), and an O_TMPFILE's row is
\*   born dirty and unknown (backing.cc:RecordTmpfile): the row is unknown
\*   (~fValid). Committed durably here, where the code's delete is at
\*   normal durability: F keeps its name in the model, so a crash image
\*   with F's old row and a later write of F would be one the code cannot
\*   reach (the start sweeps a row with nlink 0 and no name:
\*   ForgetUnnamedRows, lifetime.tla's AfterSweep; a sweep that fails is
\*   only logged and the start goes on, backing.cc:StartRun, but the row
\*   it leaves is unknown, so nothing is served from it: the premise is
\*   "the sweep ran, or the row is unknown anyway"). TLC finds that image
\*   with this delete at normal durability (ClearedMeansSynced: the old
\*   clean row beside a later write), which the model cannot rule out
\*   without the sweep and F's name.
RemovePhase1(d) ==
    [d EXCEPT !.fValid = FALSE, !.fAttr = 0, !.fattrBad = FALSE,
              !.fDirty = "mut", !.fCap = "unknown", !.fKnown = {},
              !.carried = TouchRow(@, "F")]
FRetire ==
    /\ "fretire" \in Requests /\ mode = "up" /\ running = None
    /\ dbCur.fRow /\ bCur.fn /\ ~fm.rm
    /\ fm.held = 0 /\ fm.dlive = 0 /\ ~fm.dheld /\ fm.inflight = 0
    /\ \A p \in Procs : ps[p].kind \notin FileKinds
    /\ fm.rt < MaxRetires
    /\ \E unlink \in BOOLEAN :
         IF unlink
         THEN CommitAfter(IF fm.durable
                          THEN dbOpts \cup {RemovePhase1(dbCur)}
                          ELSE {RemovePhase1(dbCur)},
                          RowGone(dbCur), FALSE)
         ELSE ~dbCur.fValid /\ Commit(RowGone(dbCur), TRUE)
    /\ fm' = [fm EXCEPT !.rm = TRUE, !.rt = @ + 1, !.seq = @ + 1,
                        !.lost = FALSE]
    /\ UNCHANGED <<bCur, bSeq, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* The relinked row's held_inodes mark and its written bit. The mark
\* whenever dcfs holds F: beside a writer it is harmless (the writer's
\* mutation row covers F, WriterLeavesMark finds the mark there when the
\* last writer leaves, and the last release ends it), and the rule is then
\* DESTROY's (DestroyReinstates). The rule with `fm.writers = 0` too
\* passed the relink configurations as well (2026-12-20): neither form is
\* wrong, and this one is the simpler.
RelinkHeldMarkCode == fm.held > 0
RelinkHeldMark == RelinkHeldMarkCode
RelinkWrittenBitCode == TRUE
RelinkWrittenBit == RelinkWrittenBitCode

\* The row a relink gives F back: dirty for a mutation, its attributes
\* unknown (a written file's, until the kernel's last FORGET: kcache.tla),
\* with the written bit and the held mark `mark`, decided from the holds
\* as they are at the transaction that writes it.
RelinkRow(d, mark) ==
    [d EXCEPT !.fRow = TRUE, !.fDent = "present", !.fValid = FALSE,
              !.fAttr = 0, !.fattrBad = FALSE, !.fDirty = "mut",
              !.fWritten = RelinkWrittenBit, !.fCap = "unknown",
              !.fHeldMark = mark, !.fKnown = {},
              !.carried = TouchRow(@, "F")]

\* LINK of the removed F (LinkRemoved), RecordRelinked's transaction; or,
\* once a relink's record failed (`nm`), a later resolve of the name that
\* gives the row back (UpsertInode's holder, ReinstateInode): the same
\* transaction at a later request, its mark from the holds then. The
\* removed record goes. A guard event of F's, as FRetire's. (No FORGET
\* here: a later fill of F with nothing open records it, as for any
\* written file in this module, "Writable opens".)
FRelink ==
    /\ "frelink" \in Requests /\ mode = "up" /\ running = None /\ fm.rm
    /\ Commit(RelinkRow(dbCur, RelinkHeldMark), FALSE)
    /\ fm' = [fm EXCEPT !.rm = FALSE, !.nm = FALSE, !.seq = @ + 1,
                        !.rlw = @ \/ fm.writers > 0]
    /\ UNCHANGED <<bCur, bSeq, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* The LINK whose record fails after the linkat (LinkRemoved,
\* removed_.NoteNamed): no row, the removed record notes the name.
FRelinkFails ==
    /\ "frelink" \in Requests /\ mode = "up" /\ running = None
    /\ fm.rm /\ ~fm.nm
    /\ fm' = [fm EXCEPT !.nm = TRUE]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, ge, running, ps, servedWrong, stamp, muts,
                   crashes, bStop>>

\* DESTROY with F a removed object whose relink's record failed: the row
\* back (RecordNamedRemoved), with the relink's mark (every hold goes on
\* through the dead mount, a writer's as DestroyWriting marks it).
\* known_bugs/relink_destroy_reinstated_current overrides it.
DestroyReinstatesCode ==
    Commit(RelinkRow(dbCur, RelinkHeldMark), FALSE)
DestroyReinstates == DestroyReinstatesCode

=============================================================================
