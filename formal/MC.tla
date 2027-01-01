\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------------- MODULE MC ---------------------------------
(***************************************************************************)
(* The model-checking root module: the configurations (MC_small.cfg,      *)
(* MC_large.cfg, MC_nolock.cfg, MC_liveness.cfg, known_bugs/*.cfg) check  *)
(* this module and bind dcfs's constants. See README.md for what each     *)
(* configuration checks and how long it takes.                            *)
(***************************************************************************)
EXTENDS dcfs

\* Every request kind, and subsets of them: for known-bug configurations
\* that leave out a request whose bug (when it was open) would otherwise
\* have stopped TLC first.
\* The attribute change of D (step 12.11) is checked by the medium
\* configurations (WithAttrChanges: MC_small, MC_recovery, MC_liveness,
\* MC_interrupt) and trace validation; the large ones and the known bugs
\* keep the request kinds they had (AllRequests), whose state spaces it
\* would multiply for a request that interleaves only with getattrs and
\* syncs under the kernel's lock.
WithAttrChanges == AllKinds
AllRequests == AllKinds \ {"attrchange"}
AllButRename == AllRequests \ {"rename"}
AllButReaddirplus == AllRequests \ {"readdirplus"}
AllButRenameAndReaddirplus == AllRequests \ {"rename", "readdirplus"}
\* MC_nolock_small (step 12.12a): the requests whose guards only bite
\* without the kernel's lock (lookups and listings that meet a mutation,
\* Mutation::Owns, the phase-1 verification of an unlink or a rename).
NolockGuardRequests == {"lookup", "readdir", "create", "unlink", "rename"}
\* MC_phase1: the unlink and the rename with the guard events of D and F
\* that hold no lock of D (UnlockedDKinds, the kernel's opens and releases
\* of F, F's setattr). MC_small has those that hold it.
Phase1Requests == {"unlink", "rename", "fopen", "frelease", "fset"}
                      \cup UnlockedDKinds
\* The rename configurations (P6 S1): renames, and the lookups and listings
\* that observe them; MC_rename (with the kernel's lock and a crash) adds
\* the sync points that clear the dirty mark a crash recovers from.
RenameNolockRequests == {"lookup", "readdir", "rename"}
RenameRequests == RenameNolockRequests \cup {"sync"}
RenameLivenessRequests == {"lookup", "rename"}
\* With creates, so that two names can exist and RENAME_NOREPLACE fails with
\* EEXIST: RenameReplies where RSys's `fails` is reachable (the mutation run,
\* P6-S1). ENOENT is not: a phase 1 that verifies excludes every other change
\* of D's names, so no request can take the source away after it.
RenameFailLivenessRequests == {"lookup", "create", "rename"}
NoReplaceOnly == {"noreplace"}
\* Every flag of a rename within D the model has (RenameFlags) but whiteout.
AllRenameFlags == {"none", "noreplace", "exchange"}
\* A plain rename or RENAME_WHITEOUT (followups row F321).
PlainOrWhiteout == {"none", "whiteout"}
\* A plain rename or an exchange, no NOREPLACE (the DotDotFollows premise).
ExchangeOrPlain == {"none", "exchange"}
\* The two-directory configurations (P6-S7, followups row F331): D's names
\* a and b, E's name c, so that a rename moves or exchanges between D and
\* E as well as within D; o1 (the first name's object at the start) is a
\* directory, so that a rename meets ENOTDIR and EISDIR, an exchange swaps
\* a file with a directory, and DotDotFollows has a `..` to follow.
TwoDirENames == {"c"}
TwoDirDirObjs == {"o1"}
\* MC_rename2.cfg (the kernel's lock, sync points, a crash): renames, the
\* lookups that fill a name of either directory on its own guard, and the
\* sync points; no listing, which MC_rename2_nolock.cfg has (with
\* RenameRequests it passed 2,976,038 distinct states, its queue growing,
\* at the 900 s timeout, 2026-11-02).
RenameSyncRequests == {"lookup", "rename", "sync"}
\* MC_rename2_small.cfg: renames and sync points alone.
RenameSyncOnly == {"rename", "sync"}
\* Renames alone: for the two-directory known bugs whose counterexample
\* takes two whole renames across D and E (E's attributes are known only
\* after a rename's refresh), deeper than the lookups and listings of
\* MC_rename2_nolock.cfg let TLC reach in the known bugs' timeout.
RenameOnlyRequests == {"rename"}
\* MC_rename2_erename.cfg (row F1513): renames, a rename of E within its
\* parent (EKinds) and sync points, so that a rename across D and E and an
\* attribute change of E overlap and E's guard in phase 3 (EAttrsOwned) is
\* exercised.
RenameERenameRequests == {"rename", "erename", "sync"}
PlainRenameOnly == {"none"}

(***************************************************************************)
(* View: what TLC uses to tell states apart (the VIEW in a .cfg). Two      *)
(* database states a crash may leave that recovery turns into the same     *)
(* cache are the same choice: a dirty state's rows and attributes are      *)
(* forgotten by RecoverDirty anyway. CrashImage keeps exactly what the     *)
(* rest of the specification reads of such a state (what RecoverDirty      *)
(* makes of it, and its dirty and clean flags), so merging them loses no   *)
(* behavior; it cuts the state space severalfold. Not used with liveness   *)
(* checking: a view can hide or invent a cycle (Specifying Systems,        *)
(* section 14.3.3, p. 244) unless it is a congruence for the               *)
(* specification and the properties.                                       *)
(***************************************************************************)
\* (A row a start may carry again, `carried`, is read as it is by a start
\* after a crash of the daemon alone, so it is kept whole: CrashImage folds
\* only the others. A start on another boot or over another instance
\* carries none and reads no `carried`: Uncarried.)
Uncarried(s) == [s EXCEPT !.carried = {}]
CrashImageD(s) ==
    IF s.dirty /\ "D" \notin s.carried THEN [RecoverD(s) EXCEPT !.dirty = TRUE]
    ELSE s
\* E's (P6-S7) likewise, when its row is dirty.
CrashImageE(s) ==
    IF s.edirty /\ "E" \notin s.carried THEN [RecoverE(s) EXCEPT !.edirty = TRUE] ELSE s
\* F's attributes likewise, when its row is dirty (whatever the reason,
\* which is kept: PowerLoss and the invariants read it). And the copy of
\* F's attributes in its held_inodes row (fKnown) of a row dirty for a
\* mutation: the start's late close only ends such a row's hold
\* (dcfs_steps.tla, LateClose), and nothing else reads the copy, so
\* states that differ only there have the same futures. (The mark itself
\* stays: the start reads it, Recover's `dheld`.)
CrashImage(s) ==
    LET s2 == CrashImageE(CrashImageD(s)) IN
    IF s.fDirty # "no" /\ "F" \notin s.carried
    THEN [s2 EXCEPT !.fValid = FALSE, !.fAttr = 0,
                    !.fDent = IF s.fDirty = "mut" /\ @ = "present"
                              THEN "unknown" ELSE @,
                    !.fCap = IF CapForgetting(s.fDirty) THEN "unknown" ELSE @,
                    !.fKnown = IF s.fDirty = "mut" THEN {} ELSE @]
    ELSE s2
\* A state a crash may leave other than the current one (dbOpts) is
\* only ever read by a power loss (PowerLoss, which picks it) and by the
\* invariants. After a power loss the start's late close reads no copy
\* of F's attributes (fKnown: it records clean, `reboot`), and no
\* invariant reads one, so states that differ only there have the same
\* futures. The current state's copy, which a daemon crash's start reads,
\* is the view's own component.
OptImage(s) == [CrashImage(Uncarried(s)) EXCEPT !.fKnown = {}]
\* The current state while dcfs is down: after a power loss (`reboot`) its
\* copy is not read either, so that OptImage's merges stay merged across
\* PowerLoss (else the view would not be a congruence, and the distinct
\* count would depend on TLC's workers).
\* CrashImage folds what RecoverDirty forgets, so it is exact only while
\* the next start surely recovers. A start that trusts the cache
\* (StartTrusts, dcfs_steps.tla) reads every row as it is, dirty ones
\* included, so a state it may still meet is kept whole. While dcfs is
\* down `clean` does not change, and `reboot` and `newinst` are only ever
\* set (PowerLoss, Remount), so a state with ~clean, `reboot` or
\* `newinst` is never met by a trusting start; any other may be (whether
\* a dead connection still lives can change before the start: DeadGone).
\* (Folding a state a trusting start meets merged states with different
\* futures: TLC kept whichever its workers reached first, so the
\* distinct-state count varied from run to run, and the behaviours of
\* the other were not checked.)
MayBeTrusted(s) == s.clean /\ ~fm.reboot /\ ~fm.newinst
DownImage(s) ==
    IF MayBeTrusted(s) THEN s
    ELSE IF fm.reboot THEN OptImage(s)
    ELSE CrashImage(IF fm.newinst THEN Uncarried(s) ELSE s)

(***************************************************************************)
(* D's epoch (directories.epoch) is read only by PopulateDirectory's phase *)
(* B, which compares it with the slot's own snapshot of it (`esnap`) and   *)
(* asks whether it is 0: D's completeness was never cleared (KeptRows,     *)
(* MayForgetNames). So the view keeps that. It only grows                  *)
(* (MarkIncomplete, RecoverD). A snapshot below the epoch                  *)
(* stays below it, and every slot's snapshot is dropped at a crash and a  *)
(* stop (ResetMemory) before a start can bump it, so what the future of a  *)
(* state depends on is not the number. No invariant or property reads it   *)
(* but to see it move. Without the fold the epoch grows without bound in a *)
(* configuration whose stops do not end its recoveries: since the stop     *)
(* makes no sync, a stop that leaves a writer's row (not clean: StopFlag)  *)
(* or a dead connection is followed by a recovering start, and D's dirty   *)
(* row, which only a sync point clears, is recovered again at each one     *)
(* (RecoverD), and nothing counts such restarts (MC_bad_time_file.cfg:     *)
(* depth 66 and growing at the 60 s timeout; its epoch reached 4 at depth  *)
(* 12).                                                                    *)
(*                                                                         *)
(* A snapshot is read only at PD_commit, and there it is the epoch: PDRead *)
(* takes it on the way in, only a recovery moves the epoch, and every slot *)
(* is empty by then. So the view forgets the snapshot, and                 *)
(* EpochSnapshotCurrent                                                    *)
(* says why it may: after every step a slot at PD_commit has the epoch as  *)
(* its snapshot, whether the step brought it there or found it there.      *)
(* Every configuration with the view checks it                             *)
(* (spec_check/subsumed_runs.h). It is a property of steps and not an      *)
(* invariant, since the view does not tell a state with an old snapshot    *)
(* from the same with a current one, and TLC checks an invariant only in a *)
(* state new to the view.                                                  *)
(***************************************************************************)
EpochView(s) == [s EXCEPT !.epoch = IF @ = 0 THEN 0 ELSE 1]
ESnapView(r) == [r EXCEPT !.esnap = 0]
EpochSnapshotCurrent ==
    [][\A p \in Procs :
         ps'[p].pc = "PD_commit" => ps'[p].esnap = dbCur'.epoch]_vars

\* F's guard clock (step 23.8) is compared only with the snapshots the
\* slots took of it (CanFillF, S2), and a snapshot is never above it, so
\* all the view keeps of it is which snapshots are still current: F's
\* concurrent held fills can touch it without bound (each one that finds
\* another's touch marks the attributes unknown and touches in turn), and
\* its raw value would make the state space infinite.
\*
\* Only at the steps that read a snapshot (FSnapPcs: S1 and FStat write it
\* first, and an fset's phase 1, whose phase 3 reads it: FAttrsOwned; a
\* create of F carries its probe's through D's statx, FC_dstat, to FC_rec)
\* is it current (1) or stale (2); everywhere else the view keeps 0.
\* Step 23.8b: the first version normalized every slot's `fsnap`,
\* including the 0 of a slot that has taken no snapshot, which read as
\* current exactly while the clock was 0. With the clock zeroed in the
\* view, a state at clock 0 and one at clock k (otherwise equal, and with
\* the same future: nothing but the guards reads the clock or a
\* snapshot) were one state, but a request arriving in either got
\* different views ("1" and "2"), so the view was not a congruence: which
\* of those successors TLC reached depended on which state it had kept,
\* and the distinct-state count on the number of workers (MC_atime.cfg:
\* 263,723 with one worker, 263,890, 263,796 and 263,848 with four).
FSnapPcs == {"S2", "FR_fill", "FG_fill", "FG_rfill",
             "FC_dstat", "FC_rec", "FL_commit", "FS_sys", "FS_pstat",
             "FS_end", "FX_fill"}
FSnapView(r) ==
    [r EXCEPT !.fsnap = IF r.pc \notin FSnapPcs THEN 0
                        ELSE IF r.fsnap = fm.seq THEN 1 ELSE 2]

(***************************************************************************)
(* An idle slot keeps the reply of the last request that held it (`rep`,   *)
(* `rb`: the reply ghost, step 12.7b). Only ReplyObservable, at the step   *)
(* that writes it, and trace validation's T_Reply (no VIEW) read it, so    *)
(* idle slots that differ only there are one state: no step's outcome      *)
(* depends on them.                                                        *)
(***************************************************************************)
IdleView(r) == IF r.pc = "idle" THEN IdleProc ELSE r

(***************************************************************************)
(* Step 23.11's configurations (born-dirty create): F not yet created, and *)
(* the candidate rules for a fill that inserts F's row (the audit's G5).   *)
(***************************************************************************)
NotYet == FALSE
\* A create's or a rename's phase 3 may fail after its syscall
\* (Phase3CanFail); a rename's syscall may fail with an error the model
\* does not tell apart (RenameCanRefuse).
CanFail == TRUE

\* F1442's configurations (MC_stop.cfg): every flag of FS_IOC_SHUTDOWN
\* (StopFlags <- AllStopFlags); known_bugs/stopped_sync_clears' sync point
\* that "succeeds" over a stopped backing filesystem (StoppedSyncFails <-
\* StopIgnored).
AllStopFlags == {"default", "logflush", "nologflush"}
StopIgnored == FALSE
\* Rule A: a child's attributes recorded only if its parent's fill is
\* allowed too.
ChildFilledIfDirOk(dirOk, childOk) == dirOk /\ childOk
\* Rule B: a row a fill inserts is born dirty when its parent's fill is
\* refused (the parent is in flight, or was touched since the snapshot).
FillMarksIfDirNotOk(newRow, dirOk) == newRow /\ ~dirOk

(***************************************************************************)
(* Step 25.28f's configurations (MC_sync_*.cfg): the periodic sync        *)
(* point's arm (SyncArm), WrittenFileSync's choices, what an fset may be  *)
(* (FSetWrites: a write, or a write or a setattr), btrfs's flushoncommit  *)
(* and the kernel's writeback clock (WritebackClock) and "aged"'s test by  *)
(* it (AgedByClock), each overriding its default in dcfs_sync.tla.        *)
(***************************************************************************)
ArmA == "A"
ArmC == "C"
ArmEach == "each"
FsyncWritten == "fsync"
AgedWritten == "aged"
On == TRUE
WriteOnly == {TRUE}
WriteOrSetattr == {TRUE, FALSE}

(***************************************************************************)
(* MC_large, MC_nolock, MC_interrupt_nolock and MC_interrupt_muts2 leave   *)
(* the periodic durable point out (CacheDurable <- NoCacheDurable; step    *)
(* 25.28b). It only puts dbCur in the place of dbOpts' state, which        *)
(* choosing the new state at the last commit has done already              *)
(* (CommitAfter), and with the same ghost, so a behavior with it breaks a  *)
(* property only if one without it does. It added about half again to the  *)
(* states of the configurations that have it, and these two run near their *)
(* timeouts; trace validation has it, and so does every other              *)
(* configuration (MC_interrupt_files, where fsync, write and interrupts    *)
(* meet, among them).                                                      *)
(***************************************************************************)
NoCacheDurable == FALSE

(***************************************************************************)
(* A configuration too large for one run may be split by where it starts:  *)
(* D with none of its names, and D with some. The two parts are a          *)
(* partition of InitPresent (SUBSET Names), so the two runs together check *)
(* exactly the initial states, and so the behaviours, of the one run.      *)
(***************************************************************************)
InitNoNames == {{}}
InitSomeNames == (SUBSET Names) \ {{}}

\* View, given what it keeps of `running` and of the slots.
ViewWith(run, slots) ==
    <<bCur, bSeq,
      EpochView(IF mode \in {"down", "recover"} THEN DownImage(dbCur)
                ELSE dbCur),
      {EpochView(OptImage(s)) : s \in dbOpts},
      mode, seq, inflight, eseq, durableD, run, slots, servedWrong,
      \* (`rel` only as what is asked of it: FHides, dcfs_atime.tla.)
      [fm EXCEPT !.seq = 0, !.rel = IF FHides THEN 1 ELSE 0],
      stamp, muts, crashes, ge, bStop>>
SlotView(q) == IdleView(ESnapView(FSnapView(ps[q])))
View == ViewWith(running, [q \in Procs |-> SlotView(q)])

(***************************************************************************)
(* SlotsView: View, with the request slots interchangeable. No step,       *)
(* invariant or property names a slot: each quantifies over Procs (\E p    *)
(* \in Procs, \A p \in Procs) or counts them, no slot's state holds        *)
(* another slot, and `running` is a slot or None. So two states that       *)
(* differ only by a permutation of the slots have the same futures, up to  *)
(* that permutation, and the same verdicts. SlotsView keeps the slots as a *)
(* bag (each slot's view, and whether it is `running`, with how many slots *)
(* have it): exactly what is left after forgetting which slot is which. It *)
(* is a congruence wherever View is (one of TLC's SYMMETRY would merge the *)
(* same states, but it picks a permutation of the raw state before the     *)
(* VIEW, so which states it merged, and the distinct-state count, would    *)
(* depend on the order TLC's workers reached them: step 23.8b's problem).  *)
(* SlotsView is sound where SYMMETRY was not adopted: it canonicalises the *)
(* slots, every invariant is symmetric in Procs (no CHOOSE over Procs, no  *)
(* named process), and its counts are equal at 1 and 3 workers             *)
(* (formal/BUILD.bazel pins them: PHASE1_DISTINCT_STATES and the rest).    *)
(* Safety only, as View.                                                   *)
(***************************************************************************)
SlotBag ==
    LET Of(q) == <<SlotView(q), running = q>>
    IN [x \in {Of(q) : q \in Procs} |->
          Cardinality({q \in Procs : Of(q) = x})]
SlotsView == ViewWith(None, SlotBag)

\* For MC_atime_relink.cfg (MaxRetires <- OneRetire): one retirement.
OneRetire == 1
=============================================================================
