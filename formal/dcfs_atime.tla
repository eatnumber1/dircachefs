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
(* advances its guard (MarkAtimeDirty), so that a sync point that   *)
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
                   running, ps, servedWrong, fm, crashes, bStop>>

\* FillHeldAttrs, given what its statx read (r.rdVer, its snapshot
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

\* FillAttrs of F (a refresh by handle): if CanFill(F), the
\* attributes; if F is held then (Context::open_files), also the row dirty,
\* atime only, and F's guard advanced (UpdateAttr's MarkIfOpen).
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
\* (Writable opens, below: the release of a writable one, `w`, also ends
\* its writes; the last such is EndWriting, EndWrites's guard event,
\* before the held fill, so that a fill that read while F was written
\* cannot record after it.)
\* (F1555: a writable open the start adopted from a dead mount ends the
\* same way, at the close a watch of its backing file sees: `dead` counts
\* at most the writers left. F1596: when a rescan of /proc begun after
\* that close finds no holder, ScanSeesNoHolder; any number of other steps
\* may come between. The scan finds none after the holder's last close,
\* DeadClose (dead > live), and it may also miss one that still has the
\* open, ScanMissesAHolder: it lists /proc once and then reads each
\* process's descriptors in turn, so a holder that forks and closes during
\* the scan leaves the open in a child it never lists, a descriptor in
\* flight in an SCM_RIGHTS message is in no process's table, and a
\* thread-group leader that has exited while its threads live shows none.
\* limitations/scan_misses_a_holder lets it miss (CacheNeverWrong); the
\* other configurations take the scan as exact (row F1605).)
ScanMissesAHolder == FALSE
ScanSeesNoHolder == fm.dead > fm.live \/ ScanMissesAHolder
FReleaseFrom(p, r) ==
    /\ \E w \in BOOLEAN :
         /\ IF w THEN fm.writers > 0 ELSE fm.opens > fm.writers
         /\ w /\ fm.adopted /\ fm.dead = fm.writers => ScanSeesNoHolder
         /\ fm' = [fm EXCEPT !.opens = @ - 1,
                             !.writers = IF w THEN @ - 1 ELSE @,
                             !.seq = IF w /\ fm.writers = 1 THEN @ + 1 ELSE @,
                             !.dead = IF w /\ fm.adopted /\ @ = fm.writers
                                      THEN @ - 1 ELSE @]
    /\ Syscall(p, [r EXCEPT !.pc = "FR_stat", !.frel = 1])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedD
    /\ UNCHANGED <<servedWrong, stamp>>
FRFill(p) ==
    /\ At(p, "FR_fill")
    /\ HeldFill(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

\* DirCacheFS::Getattr of F: while F is open for writing, from the cache
\* if valid (never: WritableOpenUnknown), else a read of the shared
\* descriptor that records nothing ("Writable opens", below); while held,
\* a held fill, answered from its statx; else from the cache if valid;
\* else a refresh by handle (a fill).
FGetattrFrom(p, r) ==
    /\ IF fm.writers > 0
       THEN IF dbCur.fValid
            THEN ServeF(dbCur.fAttr) /\ FReply(p, r)
            ELSE NoServe /\ Syscall(p, [r EXCEPT !.pc = "FG_wstat"])
       ELSE IF fm.held > 0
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
                               !.fDirty = "mut", !.fCap = "unknown"],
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
\* Phase 3: F's attributes if FAttrsOwned (the row stays a mutation's: a
\* recorded statx of F while it is held marks it dirty, atime only, which
\* a mutation's row already is), and the capability if phase 1 forgot it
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
\* F1555: whether F's security.capability may be recorded: not while a
\* dead mount's writable open of F is adopted, whose writes remove it on
\* the backing alone (Context::adopted). The getxattr's fill (FXFill), the
\* populate's record (ChildCap) and phase 3's (Phase3Cap) all ask.
\* known_bugs/adopted_cap_recorded overrides it for all three.
CapFillableCode == ~(fm.adopted /\ fm.dead > 0)
CapFillable == CapFillableCode
FSetRecordsNothing(r) == fm.writers > 0 /\ ~r.capf
\* The capability phase 3 records, if phase 1 forgot it: what it read
\* back, but not while a dead mount's writable open of F is adopted
\* (CapFillable, F1555; RecordPhase3Xattr). known_bugs/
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
          THEN /\ Commit([FSetAttrs(dbCur, r)
                              EXCEPT !.fDirty = IF fm.held > 0
                                                THEN AtimeDirty(dbCur)
                                                ELSE dbCur.fDirty,
                                     !.fCap = Phase3Cap(r)],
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
(* (FReleaseFrom) and its held fill records them current.                  *)
(***************************************************************************)

\* DirCacheFS::Open of F for writing. The kernel's file holds F, as a
\* read-only open's does.
FOpenW(p, r) ==
    /\ LET sync == FSetSync IN
       /\ Commit([dbCur EXCEPT !.fValid = FALSE, !.fAttr = 0,
                               !.fDirty = "mut", !.fWritten = TRUE,
                               !.fCap = "unknown"],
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
    /\ fm' = Written(fm)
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
\* (F1555: not while a dead mount's writable open is adopted: CapFillable,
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

=============================================================================
