\* SPDX-License-Identifier: MIT
----------------------------- MODULE dcfs_sync ------------------------------
EXTENDS dcfs_ns_mutations
(***************************************************************************)
(* A sync point (backing::SyncBacking), from the periodic                  *)
(* DirCacheFS::MaybeSyncNow. Other requests run while it waits on syncfs,  *)
(* as they will under coroutines. The kernel's FSYNC and FSYNCDIR are no   *)
(* sync point (step 25.28b): FsyncFrom below.                              *)
(***************************************************************************)

\* cache::BeginSync (the guards' clock, in `snap`; D's row in the snapshot
\* of the dirty set is implied: D only becomes dirty through a phase 1,
\* which moves the clock; E's clock, P6-S7, in `snapE`, likewise), then
\* syncfs(2): every backing write so far is durable (SyncBarrier).
S1From(p, r) ==
    /\ bSeq' = SyncBarrier(r)
    /\ Syscall(p, [r EXCEPT !.pc = "S2", !.snap = seq, !.snapE = ge.seq,
                             !.fsnap = fm.seq,
                             !.fheld = fm.held > 0,
                             !.fdirty = dbCur.fDirty # "no"])
    /\ UNCHANGED bCur /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* cache::ClearDirty, at normal durability: D's row goes only if no mutation
\* of D began or ended since BeginSync and none is in flight (CanFill's
\* test, with the snapshot); otherwise its syscall may have come after the
\* syncfs started. Context::dirty.durable is cleared either way.
\* BugSyncIgnoresMutations: the old ClearDirty, which kept only writable
\* opens (finding sync_during_mutation).
\* F's row (step 23.8) is covered on the same terms (it was in BeginSync's
\* snapshot of the dirty set: `fdirty`; a cold open's mark moves no clock),
\* and goes only if F was not open (dcfs held no descriptor for it) at
\* BeginSync nor now (cache::SyncSnapshot::open_files, Context::open_files):
\* the kernel may have read it after the syncfs began. A covered row of an
\* open F stays as atime-only (the syncfs covered the mutation it stood
\* for: it must not drive further sync points). SyncKeepsHeld(r) is the
\* test; known_bugs/atime_sync_clears_held overrides it.
SyncKeepsHeld(r) == r.fheld \/ fm.held > 0
\* Context::dirty.durable is cleared at every sync point (step 23.11:
\* known_bugs/borndirty_sync_keeps_durable overrides it with TRUE).
SyncKeepsDurable == FALSE
\* E's row (P6-S7) goes on E's own guard (ClearDirty's CanFill of each
\* row's id): no mutation of E began or ended since BeginSync (`snapE`)
\* and none is in flight. known_bugs/rename_sync_clears_e overrides it.
SyncClearsE(r) ==
    BugSyncIgnoresMutations \/ (ge.inflight = 0 /\ ge.seq <= r.snapE)
S2(p) ==
    /\ At(p, "S2")
    /\ LET r == ps[p]
           clear == BugSyncIgnoresMutations \/ (inflight = 0 /\ seq <= r.snap)
           clearE == SyncClearsE(r)
           coveredF == r.fdirty /\ fm.inflight = 0 /\ fm.seq <= r.fsnap
           fd == dbCur.fDirty
       IN Commit([dbCur EXCEPT !.dirty = IF clear THEN FALSE ELSE dbCur.dirty,
                               !.edirty = IF clearE THEN FALSE
                                          ELSE dbCur.edirty,
                               !.fDirty =
                                 IF ~coveredF THEN fd
                                 ELSE IF ~SyncKeepsHeld(r) THEN "no"
                                 ELSE IF fd = "mut" THEN "atime" ELSE fd],
                 FALSE)
    /\ durableD' = FALSE
    /\ fm' = [fm EXCEPT !.durable = SyncKeepsDurable /\ @, !.expired = FALSE]
    /\ ge' = [ge EXCEPT !.durable = FALSE]
    /\ Reply(p, ps[p], Rep("ok", {}))
    /\ UnchangedBacking /\ UNCHANGED <<seq, inflight, eseq, servedWrong, stamp>>

\* The periodic sync point's durable point of the cache (step 25.28b,
\* DirCacheFS::MakeCacheDurable: an fsync of its WAL): every commit so far
\* is durable. In the code it runs after the reply of the request whose
\* start ran the sync point, before the next request is read
\* (DirCacheFS::FinishSyncPoint); here it may run at any moment no request
\* is between two syscalls, which covers that. When it runs, and the bound
\* on what a power loss loses that this gives, is durability.tla's subject.
CacheDurable ==
    /\ mode = "up" /\ running = None
    /\ dbOpts' = {dbCur}
    /\ UNCHANGED <<bCur, bSeq, dbCur, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, fm, stamp, muts, crashes>>

(***************************************************************************)
(* The kernel's FSYNC of the file a name of D holds ("fsync") and its      *)
(* FSYNCDIR of D ("fsyncdir") (step 25.28b; DirCacheFS::Fsync, Fsyncdir):  *)
(* the fsync it asked for, passed through (FsyncOnly), then the cache's    *)
(* durable point and the reply. A sync point with no syncfs: the dirty set *)
(* stays. A power loss after the reply may still lose what the backing     *)
(* filesystem's fsync does not make durable (the no_stronger litmus        *)
(* configurations, MClitmus.tla).                                          *)
(***************************************************************************)

\* Whether an FSYNC runs a syncfs as well (before step 25.28b it did:
\* its fsync, then syncfs and the dirty set's clearing). Not the code;
\* known_bugs/sync_by_file_fsync overrides it, with the fsync as the sync
\* point's only barrier (SyncBarrier <- FsyncOnly).
FsyncSyncPoint == FALSE

\* Whether an FSYNC replies without the cache's durable point. Not the
\* code; known_bugs/fsync_skips_durable_point overrides it, and
\* FsyncedCacheDurable catches it.
FsyncSkipsDurablePoint == FALSE

\* The fsync.
FsyncFrom(p, r) ==
    /\ bSeq' = FsyncOnly(r)
    /\ Syscall(p, [r EXCEPT !.pc = "Y_reply"])
    /\ UNCHANGED bCur /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* The cache's durable point (CacheDurable's effect), and the reply. The
\* code skips the WAL's fsync when nothing committed since its last durable
\* point, and dbOpts is {dbCur} already then.
FsyncDurable(p) ==
    /\ At(p, "Y_reply")
    /\ dbOpts' = IF FsyncSkipsDurablePoint THEN dbOpts ELSE {dbCur}
    /\ Reply(p, ps[p], Rep("ok", {}))
    /\ UNCHANGED <<bCur, bSeq, dbCur>> /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* A write to the file a name of D holds (step 12.8): the kernel's WRITE   *)
(* through the file's writable open, which reaches the backing file by     *)
(* passthrough. It changes only the file's data, which no record of D's   *)
(* covers (the open's phase 1, BeginWriting, and its release are the       *)
(* file's, and files are not modelled: README, "abstractions"); it is      *)
(* here so that the crash regimes have data to reorder against D's         *)
(* entries (the litmus configurations, MClitmus.tla).                      *)
(***************************************************************************)

\* The write: the whole block (one write of new contents). The model
\* writes the file the name holds when the write runs: ENOENT if none
\* (the open by name failed).
WSys(p) ==
    /\ At(p, "W_sys")
    /\ LET o == bCur.names[ps[p].n] IN
       IF o # NoObj
       THEN /\ stamp' = stamp + 1
            /\ MutSyscall(p, [ps[p] EXCEPT !.pc = "W_reply", !.eff = "ok"],
                          [bCur EXCEPT !.data[o] = stamp])
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "W_reply",
                                             !.eff = "ENOENT"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* The reply: what the write returned.
WReply(p) ==
    /\ At(p, "W_reply")
    /\ Reply(p, ps[p], Rep(ps[p].eff, {}))
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

=============================================================================
