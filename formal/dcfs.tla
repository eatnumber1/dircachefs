\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------------- MODULE dcfs --------------------------------
EXTENDS dcfs_steps
-----------------------------------------------------------------------------
(* Properties. *)

\* What the cache says about name n (or D's attributes) agrees with the
\* backing filesystem: unknown, or the truth.
NameOK(d, b, n) ==
    LET r == ReadState(d, n) IN
    \/ r = Unknown
    \/ r = Absent /\ b.names[n] = NoObj
    \/ r = Listed /\ b.names[n] # NoObj
    \/ r \in Objs /\ b.names[n] = r
AttrOK(d, b) == d.attrValid => d.attr = b.ver
\* E's attributes likewise (P6-S7).
EAttrOK(d, b) == d.eattrValid => d.eattr = b.ever
\* F's cached attributes are never ahead of the backing filesystem's: a
\* value it has had (stamps only grow, and a power loss takes the backing
\* filesystem back to an earlier one). Exactness is FileExact's.
\* Step 23.11: F's attributes are recorded valid only while F exists (a
\* row of a lost object is answered by nodeid: an NFS handle's
\* LOOKUP("."), a GETATTR), and never behind it but for the access time
\* (the ghost `fs`, from step 23.10); F's dentry in D likewise.
FileOK(d, b) ==
    d.fRow /\ d.fValid => b.fn /\ b.fs <= d.fAttr /\ d.fAttr <= b.f
FDentOK(d, b) ==
    /\ d.fDent = "present" => b.fn /\ d.fRow
    /\ d.fDent = "absent" => ~b.fn
\* F's security.capability, when the row knows it, is the backing's
\* (dcfs_atime.tla, "The capability xattr").
CapOK(d, b) == d.fRow /\ d.fCap # "unknown" => (d.fCap = "present") = b.fc
Correct(d, b) ==
    /\ \A n \in Names : NameOK(d, b, n)
    /\ AttrOK(d, b) /\ EAttrOK(d, b) /\ FileOK(d, b) /\ FDentOK(d, b)
    /\ CapOK(d, b)

\* "No cache ahead (or behind)": while the daemon serves, everything the
\* cache could serve agrees with the backing filesystem right now --
\* including after any crash and recovery.
CacheNeverWrong == mode = "up" => Correct(dbCur, bCur)

\* No row holds the attributes of a statx with a time that is no time: dcfs
\* warns and replies them raw, and records none of them (F799). D's, E's
\* and F's rows; the ghosts are set by every fill that commits attributes
\* (DAttrs, EAttrs, FAttrs), from what its statx read.
NoBadTimeRow == ~dbCur.attrBad /\ ~dbCur.eattrBad /\ ~dbCur.fattrBad

\* Completeness never claims a name is absent that the backing filesystem
\* has. (Part of CacheNeverWrong; stated on its own as in the plan.)
CompleteNeverHides ==
    mode = "up" =>
        \A n \in DNames : (dbCur.complete /\ dbCur.dent[n] = NoRow)
                             => bCur.names[n] = NoObj

\* Every answer served from the cache matched the backing filesystem at the
\* moment it was served (see Serve).
ServedFromCacheIsCurrent == ~servedWrong

\* The tri-state rule: from a mutation's phase 1 until its phase 3 records
\* the outcome (or it fails), the records it changes read unknown.
MutatedNames(p) ==
    CASE ps[p].pc \in {"C_sys", "C_probe", "C_dstat", "C_rec", "C_fail"}
           -> {ps[p].n}
      [] ps[p].pc \in {"U_sys", "U_dstat", "U3", "U_fail"} -> {ps[p].n}
      [] ps[p].pc \in {"R_sys", "R_dstat", "R_estat", "R3", "R_fail"}
           -> {ps[p].n, ps[p].m}
      [] OTHER -> {}
\* ... and an attribute change's: D's attributes, until its End.
AttrsMutated(p) ==
    MutatedNames(p) # {} \/ ps[p].pc \in {"A_sys", "A_dstat", "A3"}
\* ... and F's (step 23.11): its setattr's, F's attributes until its End;
\* its create's, F's name in D and D's attributes until its phase 3.
TriState ==
    mode = "up" =>
        \A p \in Procs :
            /\ AttrsMutated(p) =>
                 /\ \A n \in MutatedNames(p) : ReadState(dbCur, n) = Unknown
                 /\ ~dbCur.attrValid
                 \* (P6-S7: and E's, for a rename that names E.)
                 /\ MutatedNames(p) \cap ENames # {} => ~dbCur.eattrValid
            /\ ps[p].pc \in {"FS_sys", "FS_pstat", "FS_end"} => ~dbCur.fValid
            /\ ps[p].pc \in {"EA_sys", "EA_stat", "EA3"} => ~dbCur.eattrValid
            /\ ps[p].pc \in {"FC_sys", "FC_probe", "FC_dstat", "FC_rec",
                             "FC_fail"} =>
                 dbCur.fDent = "unknown" /\ ~dbCur.attrValid

\* Whatever a crash leaves of the two disks right now, startup recovery
\* turns it into a correct cache. (Stronger than CacheNeverWrong after an
\* actual crash: it is checked in every state, for every possible crash;
\* of the backing filesystem, every state of the metadata the regime lets
\* a power loss leave: MetaCrash.)
CrashSafe == \A s \in dbOpts, t \in MetaCrash : Correct(RecoverDirty(s), t)

\* F1442: once the backing filesystem is stopped (BackingStop), every
\* database state a crash may leave recovers to a correct cache of the
\* state the stop left, which is what the administrator's remount (Remount),
\* or a power loss, gives the next start. CrashSafe at the stop covers the
\* moment itself (StopState is one of the crash states then); this is what
\* keeps it true after, while the daemon serves over the stopped filesystem
\* and its sync points fail.
StopSafe == Stopped => \A s \in dbOpts : Correct(RecoverDirty(s), StopState)

\* F1442: while the backing filesystem stays stopped, a dirty mark goes
\* (D's, E's, or F's, to atime-only or none, its row kept) only at the
\* ClearDirty of a sync point whose backing steps ran before the stop
\* (`sstop`): every step taken over the stopped filesystem fails
\* (StopFailsSync), so none clears. The model lets the stop land between a
\* sync point's steps and its ClearDirty, which the code, serving one
\* request at a time, does not; the steps' syncfs made the mark's change
\* durable before the stop, so StopState has it.
MarkCleared ==
    \/ dbCur.dirty /\ ~dbCur'.dirty
    \/ dbCur.edirty /\ ~dbCur'.edirty
    \/ /\ dbCur'.fRow /\ dbCur'.fDirty # dbCur.fDirty
       /\ dbCur'.fDirty = "no" \/ dbCur.fDirty = "mut"
NoClearWhileStopped ==
    [][Stopped /\ Stopped' /\ MarkCleared =>
         \E p \in Procs : ps[p].pc = "S2" /\ ~ps[p].sstop]_vars

\* Recovery may crash and start again (FSCQ's crash condition for
\* recovery, step 12.6): while it runs (from a crash to ProbesDone),
\* every database state a crash may leave recovers to a correct cache,
\* whatever a crash left of the backing filesystem. It is CrashSafe in the
\* recovery modes, named for what a crash during recovery relies on: that
\* recovery's own commits never leave a state it cannot start from again
\* (known_bugs/recover_clears_dirty_first: one that empties the dirty set
\* first does).
RecoveryModes == Modes \ ({"up"} \cup StopModes)
RecoveryIdempotent ==
    mode \in RecoveryModes =>
        \A s \in dbOpts, t \in MetaCrash : Correct(RecoverDirty(s), t)

\* The fast path's premise: if Context::dirty.durable has D, every database
\* state a crash may leave has D dirty.
\* (Step 23.11: for F, or a crash state with no row of F: a born-dirty row
\* is durably dirty in that sense.)
DurableSetSound ==
    /\ durableD => \A s \in dbOpts : s.dirty
    /\ fm.durable => \A s \in dbOpts : ~s.fRow \/ s.fDirty = "mut"
    \* (P6-S7: and E.)
    /\ ge.durable => \A s \in dbOpts : s.edirty

\* clean_shutdown = 1 is only ever durable with no writer's row (a
\* held_inodes row with a mutation's row) that a dead mount may still
\* write through. Since the stop makes no sync (russ, 2026-12-22) it no
\* longer means an empty dirty set. (Not StopKeepsF, which
\* known_bugs/stop_clears_writer_row overrides.) (F3014: a written hold's
\* row may be there: it holds nothing a mapping can make wrong,
\* WrittenUnknown.)
CleanMeansNoWriterRow ==
    \A s \in dbOpts :
        s.clean => ~(s.fHeldMark /\ s.fDirty = "mut" /\ ~s.fWHold)

\* Step 23.8: while dcfs holds no descriptor for F, its cached attributes are
\* the backing filesystem's exactly (what a stat is served from), unless a
\* power loss left them behind (fm.lost: the cold open's dirty row had not
\* reached the disk, and the backing filesystem kept a read's access time),
\* until they are next recorded. A daemon crash never does.
FileExact ==
    (mode = "up" /\ fm.held = 0 /\ ~fm.lost) =>
        (dbCur.fValid => dbCur.fAttr = bCur.f)
\* The same without the power-loss exception: limitations/
\* atime_power_loss_while_open expects its counterexample.
FileExactStrict ==
    (mode = "up" /\ fm.held = 0) => (dbCur.fValid => dbCur.fAttr = bCur.f)

\* F's attributes are unknown while F is open for writing (the invariant
\* checker's writable-open): the open's phase 1 marks them, and no record
\* makes them current before the last writable release. Its known bug:
\* known_bugs/fgetattr_while_writing_records_current.
WritableOpenUnknown == fm.writers > 0 => ~dbCur.fValid

\* F's attributes are unknown while dcfs holds a descriptor for it (unknown
\* on read, russ, 2026-12-19): the cold open marks them before the kernel
\* can read, and nothing records them current before the last release.
\* Its known bugs: known_bugs/atime_open_keeps_attrs,
\* known_bugs/atime_fill_while_held.
HeldUnknown == fm.held > 0 \/ fm.dheld => ~dbCur.fValid

\* Option 1 (russ, 2026-12-19): while a dead connection of this cache
\* lives, every holder of F on the dead mount may read or write it, so F's
\* row is never current: from the start (Recover, `dheld`) to DeadGone.
\* known_bugs/late_close_before_gone breaks it.
\* (F3014: a dead mount's mapping of F, `dmap`, as its opens;
\* known_bugs/mapping_only_unmarked breaks it.)
DeadConnUnknown == mode = "up" /\ (fm.dlive > 0 \/ fm.dmap) => ~dbCur.fValid

\* F3014: F's attributes are unknown while F is in the written-file set
\* (`kh`: a mapping may store to F unseen until the kernel's last FORGET),
\* and a written hold's row never holds them current, in any state a crash
\* may leave (so that its late close may end it reading nothing).
WrittenUnknown ==
    /\ fm.kh => ~dbCur.fValid /\ dbCur.fCap # "present"
    /\ \A s \in {dbCur} \cup dbOpts :
         s.fHeldMark /\ s.fWHold => ~s.fValid /\ s.fCap # "present"

\* F3014: while dcfs serves, F's row has a written hold exactly while F is
\* in this run's written-file set (`kh`) and has a row: the kind is this
\* run's, never a crashed run's (DeadOpenRow;
\* known_bugs/dead_open_keeps_written_kind).
WrittenKindExact ==
    mode = "up" =>
        (dbCur.fHeldMark /\ dbCur.fWHold <=> fm.kh /\ dbCur.fRow)

\* The start's late close (dcfs_steps.tla, LateClose) on the same boot (a
\* daemon crash) records what the last release would have (dcfs_atime.tla,
\* HeldFill) with a statx of the backing as the start finds it: F's
\* attributes current, its held_inodes row gone, and the row clean only if
\* it was and the statx is what the cold open found current. After a power
\* loss (`reboot`) it records nothing: the held_inodes row gone, F's
\* attributes unknown, the row no dirtier than it was (every access time
\* the backing has is durable then; CrashSafe and CleanNotBehind check
\* what follows). (For a row a mutation left dirty, a writer's among them,
\* or an F with no link, it only ends the hold: RecoverDirty's.)
\* (F3014: a written hold's late close reads nothing, F's attributes
\* unknown: WrittenUnknown.)
LateCloseIsAClose ==
    [][/\ mode = "recover" /\ mode' = "start"
       /\ dbCur.fRow /\ dbCur.fHeldMark /\ dbCur.fDirty # "mut" /\ bCur.fn
       /\ ~DeadOpen
       => /\ ~dbCur'.fHeldMark
          /\ dbCur.fWHold => ~dbCur'.fValid
          /\ ~dbCur.fWHold =>
             IF fm.reboot
             THEN /\ ~dbCur'.fValid
                  /\ dbCur'.fDirty \in {"no", dbCur.fDirty}
             ELSE /\ dbCur'.fValid /\ dbCur'.fAttr = bCur.f
                  /\ (dbCur'.fDirty = "no") =
                         (dbCur.fDirty = "no" /\ bCur.f \in dbCur.fKnown)]_vars
\* The premise of MC.tla's view folds of fKnown (CrashImage, OptImage,
\* DownImage): a copy of F's attributes exists only in F's held_inodes
\* row, so only the late close and the last release read it.
KnownCopyOnlyWhenHeld ==
    \A s \in {dbCur} \cup dbOpts : s.fKnown # {} => s.fRow /\ s.fHeldMark

\* The held row's bookkeeping (Product's rule for the code, 2026-12-20):
\* while dcfs serves with no writer of F and no dead connection's hold
\* (`dheld`, whose row the start keeps marked), F has a held_inodes row
\* exactly when it has a row and dcfs holds it (a writer's hold may have
\* one or not: its mutation's row covers it; and a last release between
\* its statx and its record, held above opens, still holds F with the row
\* of whichever open it was: a writer's has none, so it is left out). A
\* removed F has no row, so
\* none; its relink writes one if a read-only hold is open
\* (dcfs_atime.tla, RelinkHeldMark). known_bugs/relink_held_unmarked and
\* known_bugs/relink_held_mark_unheld break it.
\* Reach witnesses of the relink (each expected violated:
\* MC_atime_relink_reach_*.cfg): a relink with a writer open; a second
\* retirement after a relink, with a read or a write of F between; a
\* relink whose record failed.
RelinkWriterUnreached == ~fm.rlw
SecondRetireUnreached == ~(fm.rt = MaxRetires /\ fm.chg)
RelinkFailedUnreached == ~fm.nm

\* (F3014: or while F is in the written-file set, `kh`: its written hold.)
HeldMarkExact ==
    mode = "up" /\ fm.writers = 0 /\ ~fm.dheld /\ fm.held = fm.opens =>
        (dbCur.fHeldMark <=> dbCur.fRow /\ (fm.held > 0 \/ fm.kh))

\* The fill guards are balanced: a mutation is in flight on D (inflight)
\* exactly while some request is between its phase 1 and its End
\* (Mutation::End releases it on every path, an interrupt's included).
GuardsBalanced ==
    /\ inflight = Cardinality({p \in Procs : ps[p].mseq # 0})
    \* F's guard (step 23.11: the audit's G17), its setattrs'.
    /\ fm.inflight = Cardinality({p \in Procs :
                                     ps[p].pc \in {"FS_sys", "FS_pstat",
                                                   "FS_end"}})
    \* E's (P6-S7), the renames that name it.
    /\ ge.inflight = Cardinality({p \in Procs : ps[p].emseq # 0})

-----------------------------------------------------------------------------
(***************************************************************************)
(* Step 23.11: born dirty, and the dirty set's three conditions per inode  *)
(* (from step 23.10, re-expressed for D's row and F's).                     *)
(***************************************************************************)

\* F's create may still be lost: some state of the backing filesystem's
\* sequence since its last durable point has no F.
FCreateUnsynced == \E i \in 1..Len(bSeq) : ~bSeq[i].fn

\* The rule of step 23.11: no database state a crash may leave holds F's
\* row without its mark while F's create may still be lost.
BornDirty ==
    FCreateUnsynced => \A s \in dbOpts : s.fRow => s.fDirty = "mut"

\* Its consequence: whatever a crash leaves, a row of F whose object the
\* crash may have lost is in the dirty set for a mutation, so the start's
\* ProbeRecoveredRows (RowsToRecover::mutated) probes it and deletes
\* it.
LostRowProbed ==
    \A s \in dbOpts, t \in MetaCrash : s.fRow /\ ~t.fn => s.fDirty = "mut"

\* What each inode's mark covers of a backing state: D's, its entries, its
\* attributes and F's name; F's, its attributes but its access time, which
\* a mark at normal durability covers (AtimePartF); E's (P6-S7), its
\* entries and its attributes.
CoverPartD(b) == <<[x \in DNames |-> b.names[x]], b.ver, b.fn>>
CoverPartE(b) == <<[x \in ENames |-> b.names[x]], b.ever>>
CoverPartF(b) == b.fs
AtimePartF(b) == b.f
\* F's name in D, which D's mark covers; F's mark for a mutation covers it
\* too while it may stand for F's create (step 25.28f: BornDirty's
\* premise, kept by every clear of it).
FNamePartF(b) == b.fn

\* (F1442: not the administrator's remount of a stopped backing filesystem,
\* which the two properties below check as any other step: it rewinds bCur
\* only over changes whose marks are already dirty and changes no mark, and
\* StopSafe checks the state it installs ahead of time.)
CrashStep == crashes' # crashes

\* F1555: writable opens of F a dead mount holds that this run has not
\* yet taken into account (before its start's Recover: `dheld`): their
\* writes reach the backing filesystem with no mark (DeadWrite), so the
\* conditions below leave F's clauses out while there are any, and
\* DeadRowUnknown says why that is safe: F's row then holds nothing such
\* a write could make wrong.
\* (F3014: and a dead mount's mapping's stores and punches, `dmap`.)
DeadUnadopted == (fm.dw > 0 \/ fm.dmap) /\ ~fm.dheld
\* (Whenever dcfs is not serving, the row is judged as the start will make
\* it: RecoverDirty, which forgets a mutation's row's capability, a daemon
\* crash's case and a stop's with writers left, which is not clean:
\* StopFlag.)
DeadRowUnknown ==
    DeadUnadopted =>
        LET d == IF mode # "up" THEN RecoverDirty(dbCur) ELSE dbCur
        IN ~d.fRow \/ (~d.fValid /\ d.fCap # "present")

\* F3014: a row with F's written hold, F's attributes unknown and its
\* capability not present holds nothing a mapping can make wrong (a store
\* or a punch changes F's attributes, data and capability, and no name, no
\* other xattr and not the size: kernel_facts_mapping_test enumerates the
\* paths), and the hold makes the start keep F (a dead connection) or mark
\* the row an unseen store's: it stands for a mutation's mark over F's
\* attributes and capability, as an open's held row does over its access
\* time. MC_atime_mapping*.cfg read names and the capability with it.
WrittenHeld(s) ==
    s.fHeldMark /\ s.fWHold /\ ~s.fValid /\ s.fCap # "present"

\* (i) Every change of the backing filesystem a mark covers comes when every
\* database state a crash may leave has that inode dirty for a mutation
\* (F: or no row of F); an access time when F's mark is at least committed,
\* or F's attributes are unknown with F's held_inodes row there (a cold
\* open's OpenMark, committed: the row then holds nothing the change can
\* make wrong, and the held row makes the start deliver the late close).
DirtyBeforeChange ==
    [][~CrashStep =>
         /\ CoverPartD(bCur') # CoverPartD(bCur) => \A s \in dbOpts : s.dirty
         /\ CoverPartE(bCur') # CoverPartE(bCur) =>
              \A s \in dbOpts : s.edirty
         /\ CoverPartF(bCur') # CoverPartF(bCur) /\ ~DeadUnadopted =>
              \A s \in dbOpts : ~s.fRow \/ s.fDirty = "mut" \/ WrittenHeld(s)
         /\ AtimePartF(bCur') # AtimePartF(bCur) /\ ~DeadUnadopted =>
              ~dbCur.fRow \/ dbCur.fDirty # "no"
              \/ (dbCur.fHeldMark /\ ~dbCur.fValid)
      ]_vars

\* (ii) A mark goes (or F's mutation mark becomes atime-only) only when
\* nothing it covers is unsynced and nothing of the inode is in flight;
\* F's whole mark only when its access time is synced too and no kernel
\* file of F is open, or when the row it leaves has F's attributes
\* unknown with F's held_inodes row (an open F's: dcfs_atime.tla,
\* OpenMark). (F's clauses while F has a row: the mark of a row the
\* start's probe deleted covers nothing, and a create of F after that is,
\* in the code, a new inode with a row of its own; the model reuses F.)
\*
\* Why fm.opens = 0 and not fm.held = 0: a last release in flight (at
\* FR_stat, before FR_fill) still holds F, but with no kernel file open
\* nothing in the model changes F before its record but the dead mount:
\* FRead needs fm.opens > 0, FPWrite needs fm.writers > 0, DeadWrite is
\* DeadUnadopted's case, DeadRead (fm.dlive > 0) leaves F unknown
\* (DeadConnUnknown, `dheld`: no release records it clean), and a setattr marks F "mut" first. And that
\* release's record is marked: a writable open cleared fKnown (FOpenW), so
\* HeldFillMark records F atime-dirty with a guard touch. A writable
\* MAP_SHARED mapping that outlives its close changes F with no open
\* (FMapStore, with "fmap": dcfs_atime.tla, "Writable mappings"): F is in
\* the written-file set then, its attributes unknown and its written hold
\* standing for a mark (WrittenHeld), until the kernel's last FORGET.
UnsyncedPart(part(_)) == \E i \in 1..Len(bSeq) : part(bSeq[i]) # part(bCur)
\* (A step that makes F a removed object deletes F's row with its mark:
\* no record of F is left for the mark to cover, so F's clauses leave it
\* out. Only FRetire, with "fretire": dcfs_atime.tla.)
FRetires == ~fm.rm /\ fm'.rm
FMarkGoes ==
    /\ dbCur.fRow /\ dbCur.fDirty # "no" /\ dbCur'.fDirty = "no"
    /\ ~FRetires
FMutationMarkGoes ==
    /\ dbCur.fRow /\ dbCur.fDirty = "mut" /\ dbCur'.fDirty # "mut"
    /\ ~FRetires
ClearOnlyAfterSync ==
    [][~CrashStep =>
         /\ dbCur.dirty /\ ~dbCur'.dirty =>
              ~UnsyncedPart(CoverPartD) /\ inflight = 0
         /\ dbCur.edirty /\ ~dbCur'.edirty =>
              ~UnsyncedPart(CoverPartE) /\ ge.inflight = 0
         /\ FMarkGoes \/ FMutationMarkGoes =>
              /\ ~UnsyncedPart(CoverPartF) \/ DeadUnadopted
                 \/ WrittenHeld(dbCur')
              /\ fm.inflight = 0
         /\ FMutationMarkGoes => ~UnsyncedPart(FNamePartF)
         /\ FMarkGoes =>
              \/ /\ ~UnsyncedPart(AtimePartF) \/ DeadUnadopted
                 /\ fm.opens = 0
              \/ (dbCur'.fHeldMark /\ ~dbCur'.fValid)
      ]_vars

\* A COMMIT whose fsync fails is told as failed, but its bytes may stay in the
\* WAL, and a power loss may leave it (row F3273). There is no step for it here:
\* what follows is what follows the same commit when it succeeds. The run is
\* then poisoned (durability.tla, Serving): it serves no more, so
\* it makes no more changes, and no start takes its cache before a reboot. A
\* power loss then finds the database with the commit or without it, over what
\* the backing filesystem may be left as. A commit that succeeds leaves the
\* choice of both (CommitAfter), and this says that its step leaves the backing
\* filesystem as it was. So each such state is one that CrashSafe has seen.
CommitChangesNoBacking ==
    [][~CrashStep /\ <<dbCur, dbOpts>>' # <<dbCur, dbOpts>> =>
         UNCHANGED <<bCur, bSeq, bStop>>]_vars

\* (iii) Recovery forgets everything a dirty inode's records hold: D's
\* names, F's name, D's attributes; F's attributes, and its dentry if F is
\* dirty for a mutation; E's names and attributes.
RecoveryForgetsDirty ==
    \A s \in dbOpts :
        LET r == RecoverDirty(s) IN
        /\ s.dirty => /\ \A n \in DNames : ReadState(r, n) = Unknown
                      /\ ~r.attrValid /\ r.fDent = "unknown"
        /\ s.fDirty # "no" => ~r.fValid
        /\ s.fDirty = "mut" => r.fDent # "present"
        /\ s.edirty => /\ \A n \in ENames : ReadState(r, n) = Unknown
                       /\ ~r.eattrValid

-----------------------------------------------------------------------------
(* Effect points (step 12.7, SibylFS's call, effect, return): each request *)
(* has at most one step at which what other requests see of D changes,    *)
(* and it is the backing syscall of a mutation; a fill's effect is on the  *)
(* cache only, at its commit, and changes nothing anyone sees. They are   *)
(* properties of steps ([][A]_vars), so TLC checks them on every           *)
(* transition: the observer reads D between any two steps.                *)

\* What another request would see of D now: each name's object (or NoObj)
\* and D's attributes, from the cache where it knows them, else from the
\* backing filesystem (the fill such a request would make).
Observed(d, b) ==
    [names |-> [n \in Names |->
                  LET r == ReadState(d, n) IN
                  IF r \in {Unknown, Listed} THEN b.names[n]
                  ELSE IF r = Absent THEN NoObj ELSE r],
     ver |-> IF d.attrValid THEN d.attr ELSE b.ver,
     ever |-> IF d.eattrValid THEN d.eattr ELSE b.ever,
     \* F's name in D (step 23.11), likewise.
     fn |-> IF d.fDent = "unknown" THEN b.fn ELSE d.fDent = "present"]

\* Crash refinement (Yggdrasil's, the top property of step 12.8): whatever
\* a power loss leaves of the two disks, what dcfs serves of D once
\* recovery has run (each name and D's attributes, from the recovered
\* cache where it knows them, else from the backing filesystem; a file's
\* contents always from the backing file) is a state the backing
\* filesystem itself may be left in by that power loss, under the
\* regime: dcfs adds no crash outcome. It follows from CrashSafe (a
\* correct cache serves the backing's own state), so it is redundant but
\* not vacuous, and weaker: it would accept dcfs serving another state the
\* regime admits than the one the backing was actually left in, which
\* CrashSafe rules out. Stated for what it says. It covers D only: F's
\* cached attributes may be behind the backing filesystem's after a power
\* loss (FileOK, FileExact's `lost`; limitations/atime_power_loss_while_open).
CrashRefines ==
    LET m == MetaCrash
        dm == {DMeta(x) : x \in m}
    IN \A s \in dbOpts, t \in m : Observed(RecoverDirty(s), t) \in dm

\* What the cache knows: the names it answers without the backing
\* filesystem, and whether D's (and E's) attributes are valid.
Known(d) == [names |-> {n \in Names : ReadState(d, n) # Unknown},
             attrs |-> d.attrValid, eattrs |-> d.eattrValid]

\* The step is a mutation's backing syscall: the actions CSys, USys, RSys,
\* ASys (and a file's write, WSys, which changes nothing of D's)
\* themselves, not merely a step from their pc (another step from there,
\* such as an interrupt, is no effect point).
SyscallStep == \E p \in Procs :
                 \/ CreateSyscall(p) \/ UnlinkSyscall(p) \/ RenameSyscall(p)
                 \/ AttrChangeSyscall(p) \/ WriteSyscall(p)
                 \/ EAttrChangeSyscall(p)
                 \/ FileCreateSyscall(p)

\* The fills the trace validation adds outside any request slot (a child's
\* or parent's row, the root's attributes at InitRoot: Trace.tla's
\* GetattrWhole); none in the model itself. Trace.cfg overrides it.
OutOfSlotFill == FALSE

\* The step records what was read: a fill's commit (a resolve, a
\* population, an attribute fill) or a mutation's phase 3.
CommitStep ==
    \/ \E p \in Procs :
         \/ ResolveCommit(p) \/ PopulateCommit(p) \/ ReaddirplusFill(p)
         \/ GetattrFill(p) \/ CreatePhase3(p) \/ UnlinkPhase3(p)
         \/ RenamePhase3(p) \/ AttrChangePhase3(p) \/ EAttrChangePhase3(p)
         \/ FileCreatePhase3(p)
         \/ ps[p].pc = "RN_probe" /\ InterruptFrom(p, ps[p])
    \/ OutOfSlotFill

Serving == mode = "up" /\ mode' = "up"

\* What other requests see of D changes only at a mutation's backing
\* syscall: never at its phase 1 or phase 3, never at a fill, never at a
\* step of a request that has no syscall (nor at an interrupt). Each
\* request reaches its syscall at most once, so it has at most one effect
\* point.
EffectAtSyscall ==
    [][(Serving /\ Observed(dbCur', bCur') # Observed(dbCur, bCur))
         => SyscallStep]_vars

\* ... and the backing filesystem changes only there (while serving; a
\* crash may undo unsynced changes, which is no request's effect).
\* (F's backing attributes change at its setattr's syscall and at the
\* kernel's reads and passthrough writes, FRead and FPWrite, and a dead
\* mount's, DeadWrite (F1555) and DeadRead: the effect points of those;
\* F3014: a mapping's stores, FMapStore and DeadMapStore.)
BackingAtSyscall ==
    [][(Serving /\ bCur' # bCur)
         => SyscallStep \/ FRead \/ FPWrite \/ DeadWrite \/ DeadRead
            \/ FMapStore \/ DeadMapStore
            \/ \E p \in Procs : FileSetSyscall(p)]_vars

\* The cache learns (a name it did not know, or D's attributes) only at a
\* commit of what a request read (an ended population's at its interrupt);
\* that changes nothing anyone sees
\* (EffectAtSyscall).
CacheLearnsAtCommit ==
    [][(Serving /\ (Known(dbCur').names \ Known(dbCur).names # {}
                    \/ (Known(dbCur').attrs /\ ~Known(dbCur).attrs)
                    \/ (Known(dbCur').eattrs /\ ~Known(dbCur).eattrs)))
         => CommitStep]_vars

\* A successful mutation's phase 3 is one commit (russ, 2026-12-13, row
\* F1513: "make sure there's a ratchet that prevents more transactions
\* being added"): from its syscall to its reply, a step of the mutation's
\* own that commits ends that stretch. Phase3Pcs are the pcs from a
\* successful syscall to the reply (a phase 3 in two transactions breaks
\* this: known_bugs/borndirty_two_commits, premise_phase3_one_commit).
\* Not a failed syscall's pcs (C_fail, U_fail,
\* R_fail, R_fail2): a failed mutation Ends and re-resolves its names, a
\* fill of its own, as before row F1513. Two limits: a commit is seen only
\* when it changes the cache (dbCur' # dbCur), so one that writes nothing
\* new, say a phase 3 that owns nothing followed by another commit that
\* also changes nothing, passes; and the property says nothing of the
\* transactions the code begins around it. Both are what
\* dcfs/dir_cache_fs_slope_test.cc's TransactionCountTest pins: the exact
\* transactions and commits of each request, failed mutations' included.
\* (A ghost count of each slot's commits would make the property exact.
\* It would add no state where it holds, the count going back to 0 at the
\* same step as the reply, but a field of every slot and a write in
\* every commit step: not added.)
Phase3Pcs ==
    {"C_probe", "C_dstat", "C_rec", "U_dstat", "U3", "R_dstat", "R_estat",
     "R3", "A_dstat", "A3", "FS_pstat", "FS_end", "EA_stat", "EA3",
     "FC_probe", "FC_dstat", "FC_rec", "FC_mark"}
Phase3OneCommit ==
    [][Serving =>
         \A p \in Procs :
             (ps[p].pc \in Phase3Pcs /\ ps'[p] # ps[p] /\ dbCur' # dbCur)
                 => ps'[p].pc \notin Phase3Pcs]_vars

-----------------------------------------------------------------------------
(* Replies (step 12.7b, SibylFS's observation: call, effect, return).      *)
(* Every reply is one the backing filesystem gave: for a mutation that     *)
(* reached its syscall, the result of that syscall, its effect point       *)
(* (EffectAtSyscall); for an answer (a lookup's entry, a listing, D's      *)
(* attributes, an unlink's or rename's ENOENT from its resolve), what the  *)
(* backing filesystem answered at some instant between the request's call  *)
(* and its reply; EAGAIN and EINTR, which report that nothing happened,    *)
(* only from a request that had no effect (no syscall, or a failed one: a  *)
(* failed mutation whose re-resolve is interrupted replies EINTR, not its  *)
(* syscall's error, ReresolveAfterFailure). The instants are the backing   *)
(* states while the request was in flight: the one at its call, and each   *)
(* one a syscall made since (the backing changes at nothing else:          *)
(* BackingAtSyscall). An answer served from the cache is checked against   *)
(* the backing filesystem too, not against what the cache says: where the  *)
(* protocol lets the cache know an answer (CacheNeverWrong), that is the   *)
(* backing's answer at the instant it is served.                           *)

\* The answers a request (slot state r) has had from the backing filesystem
\* since its call: those it remembered (`win`) and those it has now.
Window(r) == r.win \cup BAns(r, bCur)

\* The kinds of answer a request of kind k replies (found and negative
\* entries are one kind): what its reply must carry, all of it.
QK(x) == IF x.k \in {"found", "neg"} THEN "entry"
         ELSE IF x.k = "part" THEN "list" ELSE x.k
QueryKinds(k) ==
    CASE k \in {"lookup", "unlink", "rename"} -> {"entry"}
      [] k = "getattr" -> {"attr"}
      [] k \in Listings \ {"readdirplus"} -> {"list"}
      [] k = "readdirplus" -> {"list", "attr"}
      [] OTHER -> {}

\* The reply v of request r (its slot state at the step that replied) is
\* one the backing filesystem gave.
ReplyWitnessed(r, v) ==
    CASE r.kind \in FileKinds ->
           /\ v.a = {}
           /\ \/ v.e = IF r.eff = None THEN "ok" ELSE r.eff
              \* A create whose phase 3 failed replies EEXIST, which the
              \* backing filesystem answers at the reply (step 11.4).
              \/ r.kind = "fcreate" /\ r.eff = "ok" /\ v.e = "EEXIST"
                 /\ bCur.fn
              \* Interrupted before its syscall (step 22.5).
              \/ v.e = "EINTR" /\ r.eff = None
      [] v.e \in {"EAGAIN", "EINTR"} -> r.eff # "ok" /\ v.a = {}
      \* A rename whose phase 1 a full cache refused made no syscall (R1Failed).
      [] v.e = "ENOSPC" -> r.kind = "rename" /\ r.eff = None /\ v.a = {}
      [] r.eff # None ->
           /\ v.a = {}
           /\ \/ v.e = r.eff
              \* A create of D's whose phase 3 failed replies EEXIST, as the
              \* fcreate above (CreatedButNotCompleted; row F1513's
              \* CRecFailed): the backing answers it, the name existing. A
              \* linkcreate's replies its success (0).
              \/ r.kind = "create" /\ r.eff = "ok"
                 /\ v.e = "EEXIST" /\ bCur.names[r.n] # NoObj
      \* A sync point whose backing step failed replies EIO (step 25.28f).
      [] r.kind \in SyncKinds ->
           v.e = (IF r.fail = {} THEN "ok" ELSE "EIO") /\ v.a = {}
      [] OTHER ->
           /\ v.a # {}
           /\ \A x \in v.a :
                \/ x \in Window(r)
                \* Some names of a listing (RDPartFrom).
                \/ /\ x.k = "part"
                   /\ \E w \in Window(r) : w.k = "list" /\ x.s \subseteq w.s
           /\ {QK(x) : x \in v.a} = QueryKinds(r.kind)
           /\ IF r.kind \in {"unlink", "rename"}
              THEN v.e = "ENOENT" /\ \A x \in v.a : x.k = "neg"
              ELSE v.e = "ok"

\* A request that arrived and replied in one step (an answer served from
\* the cache at once): its only instant is the current one.
ImmediateWitnessed(v) ==
    IF v.k \in FileKinds THEN v.e = "ok" /\ v.a = {}
    ELSE /\ v.e = "ok" /\ v.a # {} /\ \A x \in v.a : AnswerOK(x, bCur)
         /\ {QK(x) : x \in v.a} = QueryKinds(v.k)

\* Every reply is one the backing filesystem gave (above). A reply is the
\* step at which a slot becomes idle, or an idle slot flips `rb` (a request
\* that arrived and replied at once).
ReplyObservable ==
    [][\A p \in Procs :
         (Serving /\ ps'[p].pc = "idle"
                  /\ (ps[p].pc # "idle" \/ ps'[p].rb # ps[p].rb))
           => IF ps[p].pc = "idle" THEN ImmediateWitnessed(ps'[p].rep)
              ELSE ReplyWitnessed(ps[p], ps'[p].rep)]_vars

\* An FSYNC's or FSYNCDIR's reply comes after the cache's durable point: a
\* power loss after it loses no commit made before it (the inode rows an
\* NFS client's handles name among them). Checked in the configurations
\* with FSYNCs (MC_litmus_fsync_*.cfg).
FsyncedCacheDurable ==
    [][\A p \in Procs :
         (Serving /\ ps[p].pc = "Y_reply" /\ ps'[p].pc = "idle")
           => dbOpts' = {dbCur'}]_vars

\* Step 25.28f: a client's FUSE_SYNCFS or FSYNC of F replies after the
\* cache's durable point, as FsyncedCacheDurable.
ClientSyncCacheDurable ==
    [][\A p \in Procs :
         (Serving /\ ps[p].pc = "S2" /\ ps'[p].pc = "idle"
                  /\ ps[p].kind \in ClientSyncKinds)
           => dbOpts' = {dbCur'}]_vars

\* Step 25.28f: the bound on the dirty set. A periodic sync point whose
\* steps all succeeded, with no mutation since its snapshot nor in flight,
\* leaves no row dirty but an access-time row of F, and F's row if F's
\* change was younger than the kernel's writeback horizon at BeginSync
\* (`fyoung`), or F is open for writing or kept for a dead connection
\* (SyncKeepsWriting: writes may come after any syncfs). It holds with WrittenFileSync = "fsync", with "aged" when
\* its test is the clock's (AgedByClock, MC_sync_*_aged.cfg), and on
\* arm C when the commit persists F's kind; with "keep" otherwise it is a
\* reach witness: a row of F that stays dirty until a client's FSYNC or
\* FUSE_SYNCFS (MC_sync_*_bound). With "aged"'s test free (FsyncChoices)
\* a point may keep any row of F, so the bound rests on the test.
SyncPointEmpties ==
    [][\A p \in Procs :
         (/\ Serving /\ ps[p].pc = "S2" /\ ps'[p].pc = "idle"
          /\ ps[p].kind = "sync" /\ ps[p].fail = {}
          /\ inflight = 0 /\ seq <= ps[p].snap
          /\ ge.inflight = 0 /\ ge.seq <= ps[p].snapE
          /\ fm.inflight = 0 /\ fm.seq <= ps[p].fsnap)
           => /\ ~dbCur'.dirty /\ ~dbCur'.edirty
              /\ dbCur'.fDirty = "mut" => ps[p].fyoung \/ SyncKeepsWriting]_vars

\* Step 25.28f: a periodic sync point starts only for a row its steps
\* can clear: D's or E's (every arm has a step for them), or F's row of a
\* mutation, or F's access-time row past the dirtytime expiry, if the
\* steps it takes cover it (CoversF). With no row at all one may start, as
\* it always could: it changes nothing. A row of F no step of the point
\* covers ("keep" on arm A; on arm C a row with a write in it and no
\* flushoncommit) waits for a client's sync and drives no point; nor does
\* one kept for a dead connection, which no point clears (row F3020;
\* known_bugs/sync_kept_row_drives). (The code
\* also waits for a mutation's row to reach the kernel's expiry, row F1062;
\* the model has no clock for it: durability.tla's NoEarlySyncfs.)
PeriodicPointHasWork ==
    [][\A p \in Procs :
         (ps[p].pc = "idle" /\ ps'[p].pc = "S2" /\ ps'[p].kind = "sync")
           => \/ dbCur.dirty \/ dbCur.edirty \/ dbCur.fDirty = "no"
              \/ /\ (dbCur.fDirty = "mut" /\ ~fm.dheld) \/ fm.expired
                 /\ CoversF(ps'[p], ps'[p].steps)
              \* (Arm "each": an unseen store's row goes with the rest, a
              \* point of its own here.)
              \/ SyncArm = "each" /\ dbCur.fDirty = "store"]_vars

\* Step 25.28f (russ, 2026-11-15, on the window after the kernel's
\* writeback and before the sync point's): whatever a power loss leaves of
\* the two disks, no row the recovered cache holds as clean is behind what
\* the backing filesystem kept. D's entries and attributes, E's, F's name
\* and F's size and other attributes are exact or unknown already
\* (CrashSafe: NameOK, AttrOK, EAttrOK, FDentOK, and FileOK's `fs`); what
\* is left is F's access time, behind under one exception, which the model
\* names: AtimeMarkDropped.
\*
\* The exception: a commit at normal durability that would bring F's row
\* up to the access time, which a power loss may drop while the backing
\* filesystem keeps the access time of a read: a mark of F's (the cold
\* open's unknown, OpenMark; the last release's, HeldFillMark; FCRec's and
\* FCMark's), or a fill that records F's newer attributes after an earlier
\* power loss dropped the mark (fm.lost, which that fill resets at its
\* commit, not at its durable point: MC_borndirty.cfg, a power loss,
\* recovery, then a lookup's fill). The crash state's row is behind in the
\* access time only, and some database state a crash may leave holds F's
\* mark, F's attributes unknown with its held_inodes row, or F's newer
\* attributes; or fm.lost. Its window runs from the mark's commit to the cache's next
\* durable point (CacheDurable, or a kSync commit) after the commit that
\* brings the row up to date, which no sync point's choice moves: "aged"
\* moves when F's row is cleared, not when the cache is durable.
\* known_bugs/sync_mark_no_allowance takes it away.
AtimeMarkDropped(s, t) ==
    \/ fm.lost
    \/ t.fs <= s.fAttr /\ (s.later \/ MarksF(s, s))
CleanNotBehind ==
    \A s \in dbOpts, t \in MetaCrash :
        FBehind(RecoverDirty(s), t) => AtimeMarkDropped(s, t)

\* Step 25.28f: no clear of a row is in a state a crash may leave before
\* the backing step it depends on has returned. A database state with D's
\* (E's, F's) row clean has nothing of what that row's mark covers
\* unsynced on the backing filesystem (F's: but its access time, the
\* exception above). ClearDirty's commit is at normal durability: a power
\* loss may drop it, and the state it leaves then has the row dirty.
ClearedMeansSynced ==
    \A s \in dbOpts :
        /\ ~s.dirty => ~UnsyncedPart(CoverPartD)
        /\ ~s.edirty => ~UnsyncedPart(CoverPartE)
        /\ s.fRow /\ s.fDirty = "no" =>
             /\ ~UnsyncedPart(CoverPartF) \/ DeadUnadopted \/ WrittenHeld(s)
             /\ ~UnsyncedPart(FNamePartF)

\* Step 25.28f: F's row's written bit is a mutation row's, in every state
\* a crash may leave, and the cache's row has it whenever a write of F is
\* not yet written back (FWritePending): what the code reads in place of
\* the page cache covers every write, the fast path's too.
\* (F3014: or an unseen store's row, which has it. A mapping's stores,
\* which dcfs never sees, the second clause cannot hold for: the
\* configurations with "fmap" check the first alone, WrittenBitRows;
\* README, "Limits".)
WrittenBitRows ==
    \A s \in dbOpts : s.fWritten => s.fDirty \in {"mut", "store"}
WrittenBitSound ==
    /\ WrittenBitRows
    \* (With "fretire", not while F has no row: removed, or after a crash
    \* while it was; the relink's row must have the bit, RelinkWrittenBit.
    \* Without it, every state as before.)
    /\ FWritePending /\ (dbCur.fRow \/ "fretire" \notin Requests)
         => dbCur.fWritten

\* Row F3025: while F may be stored to unseen (UnseenStoresMark: a mapping
\* until the kernel's last FORGET, or a dead connection's holders), a
\* mutation's row has the written bit, so no commit alone clears it (arm C,
\* CommitCoversF): an fsync of F after the last such store does.
UnseenStoreBit ==
    (fm.kh \/ fm.dheld) /\ dbCur.fRow /\ dbCur.fDirty = "mut" =>
        dbCur.fWritten

\* F3014's reach witness (MC_atime_mapping_reach_deadmap.cfg, expected
\* violated): a dead writer maps F after the crash (DeadMap), so the
\* mapping configurations check a mapping no run of dcfs saw made.
DeadMapUnreached == [][~DeadMap]_vars
\* F3038's (MC_atime_mapping_reach_stopends.cfg, expected violated): a stop
\* ends a written hold.
StopEndsUnreached == [][~StopEndsHold]_vars
\* (MC_atime_mapping_reach_lostrelease.cfg, expected violated): a stop with
\* F open for writing, as far as the daemon knows, may be clean.
WriterStopCleanUnreached ==
    [][~(/\ mode = "up" /\ mode' = "stop_flag" /\ fm.writers > 0
         /\ ~StopKeepsF(dbCur'))]_vars
\* F3029's (MC_atime_reach_keptname.cfg, expected violated): a recovery
\* forgets what is known of an F that was only read, and keeps its name.
RecoveredNameUnreached ==
    [][~(/\ Recover /\ "F" \in DirtyObjects(ToRecover(dbCur))
         /\ dbCur'.fDirty = "atime" /\ dbCur'.fDent = "present")]_vars

\* Reach witnesses of step 25.28f's windows (MC_sync_*_window*.cfg; each
\* is expected to be violated, the trace being the window). The write's:
\* F's write is durable through the kernel's writeback, the sync point has
\* cleared F's row, and a power loss may still drop that clear (it is the
\* window's last moment: ClearDirty committed, the cache not yet durable).
ClearDropUnreached ==
    ~(/\ mode = "up" /\ crashes < MaxCrashes
      /\ dbCur.fRow /\ dbCur.fDirty = "no"
      /\ \E s \in dbOpts : s.fRow /\ s.fDirty = "mut")
\* The exception's, at its widest: every power loss keeps an access time
\* the cache's row is behind, and the database may drop the mark.
AtimeLossUnreached ==
    ~(/\ mode = "up" /\ crashes < MaxCrashes
      /\ \E s \in dbOpts :
           \A t \in MetaCrash : FBehind(RecoverDirty(s), t))
\* F1442 with F1630's dead connection (MC_stop_dead_conn.cfg,
\* MC_stop_remount_held.cfg; each expected to be violated): a backing
\* filesystem stopped while a dead connection of this cache lives (its
\* reads and writes go on over the stop), and the administrator's remount
\* while F's row is marked held (the start after it delivers the late
\* close over the remounted filesystem).
StopDeadConnUnreached == ~(Stopped /\ fm.dlive > 0)
RemountHeldUnreached == [][~(Remount /\ dbCur.fHeldMark)]_vars
\* The clock's, that it is not a timer of dcfs's (MC_sync_*_clock_*.cfg):
\* the kernel's writeback lands while a periodic point that found F's
\* change young has taken its steps and not yet cleared, and a power loss
\* follows;
WritebackInPointLossUnreached ==
    [][~(/\ \E p \in Procs : /\ ps[p].pc = "S2" /\ ps[p].kind = "sync"
                             /\ ps[p].fyoung /\ ~fm.young
         /\ crashes' = crashes + 1 /\ PowerLoss)]_vars
\* two periodic points begin while F's change stays young, with no
\* writeback between them (the ghost `clk`, ClockWitness);
YoungPointsUnreached ==
    [][~(\E p \in Procs :
           /\ ps[p].pc = "idle" /\ ps'[p].pc = "S2" /\ ps'[p].kind = "sync"
           /\ fm.young /\ fm.clk = "ypoint")]_vars
\* and the kernel's writeback twice with no periodic point between.
WritebackTwiceUnreached ==
    [][~(KernelWriteback /\ fm.clk = "kw")]_vars

\* An unlink's or rename's phase 1 does not verify: it writes nothing and
\* waits to resolve again (Phase1Refusal), or replies EAGAIN (ReplyEagain).
Refused(p) ==
    /\ Serving /\ ps[p].pc \in {"U1", "R1"}
    /\ \/ ps'[p].pc \in {"U_wait", "R_wait"}
       \/ ps'[p].pc = "idle" /\ ps'[p].rep.e = "EAGAIN"

\* Without the kernel's lock, only where a change of D's entries began or
\* ended since the request arrived, or is in flight: never for a guard
\* event of D that leaves its names as they were (an attribute change, a
\* rename of D, a prune). Checked in MC_nolock_small.cfg.
RefusedOnlyForAnOverlap ==
    [][\A p \in Procs :
         Refused(p) => (EntriesInFlight \/ eseq > ps[p].rsnap)]_vars

\* With the kernel's lock, an unlink or rename is never refused: what it
\* resolved is what its names hold at its phase 1, whatever else runs
\* (the request kinds that hold no lock of D among them: UnlockedDKinds,
\* the kernel's opens, releases and reads of F). So the code's phase 1
\* has nothing to verify. Checked in MC_small.cfg and MC_phase1.cfg;
\* known_bugs/phase1_reads_every_guard_event, the verification of every
\* guard event of D that the code had, violates it.
NotRefusedUnderTheLock ==
    [][KernelDirLock => \A p \in Procs : ~Refused(p)]_vars

\* No request of kind k replies EAGAIN, with the kernel's lock or without
\* it (docs/design.md, "waiting or ... retrying without bound"). On the
\* reply step: the VIEW forgets an idle slot's reply (IdleView), so an
\* invariant over it could miss one. (TLC finds the action of a property
\* only through definitions with no parameters: hence two properties.)
NotRefusedStep(k) ==
    \A p \in Procs :
      (Serving /\ ps[p].pc # "idle" /\ ps[p].kind = k /\ ps'[p].pc = "idle")
        => ps'[p].rep.e # "EAGAIN"
RenameNeverRefused == [][NotRefusedStep("rename")]_vars
UnlinkNeverRefused == [][NotRefusedStep("unlink")]_vars

-----------------------------------------------------------------------------
(* A rename is atomic (docs/plan/notes/p6-rename-tests-design-2026-10-31.md, *)
(* section 3.2). Each property is stated for rename by name, though a      *)
(* general one (EffectAtSyscall, ReplyObservable, CrashSafe) implies part  *)
(* of it, as CrashRefines is.                                              *)

\* What other requests see of D's names changes at a rename's syscall
\* exactly as the backing's renameat2 changes them (taken as one atomic
\* step, as given), and nothing on its failure; at any other step of an
\* in-flight rename, its two names change only at another request's
\* syscall. No partial rename is ever visible on top of the backing's:
\* dcfs's phase 1 marks and phase 3 writes expose none.
RenameObservedAtomic ==
    [][Serving =>
         LET o == Observed(dbCur, bCur).names
             o2 == Observed(dbCur', bCur').names
         IN \A p \in Procs :
              LET r == ps[p] IN
              /\ RenameSyscall(p) =>
                   o2 = IF ps'[p].eff = "ok"
                        THEN RenamedNames(o, r.n, r.m, r.fl) ELSE o
              /\ (r.kind = "rename" /\ r.pc # "idle" /\ ~SyscallStep)
                   => o2[r.n] = o[r.n] /\ o2[r.m] = o[r.m]]_vars

\* From a rename's failed syscall to its reply, what other requests see of
\* its two names is the backing's (which the failure left as they were),
\* and the reply is the syscall's error (EINTR if the re-resolve after it
\* is interrupted). A rename whose syscall succeeded replies success,
\* whatever the cache could record of it.
RenameErrorAtomic ==
    [][Serving =>
         \A p \in Procs :
           /\ (ps'[p].kind = "rename" /\ ps'[p].eff \notin {None, "ok"})
                => \A x \in {ps'[p].n, ps'[p].m} :
                     Observed(dbCur', bCur').names[x] = bCur'.names[x]
           /\ (ps[p].kind = "rename" /\ ps[p].eff \notin {None, "ok"}
               /\ ps'[p].pc = "idle")
                => ps'[p].rep.e \in {ps[p].eff, "EINTR"}
           /\ (ps[p].kind = "rename" /\ ps[p].eff = "ok"
               /\ ps'[p].pc = "idle")
                => ps'[p].rep.e = "ok"]_vars

\* Whatever a power loss leaves of the two disks, what dcfs serves of D's
\* names once recovery has run is exactly what the backing was left with:
\* CrashRefines with equality on the names, not membership in the
\* regime's states (membership would accept the old pair served after
\* the backing kept the rename).
RenameCrashAtomic ==
    \A s \in dbOpts, t \in MetaCrash :
        Observed(RecoverDirty(s), t).names = t.names

(***************************************************************************)
(* The `..` of a moved directory (P6-S7; the design note's R10 and R12).   *)
(* dcfs answers a directory's `..` from the cache: CachedParentOf is the  *)
(* directory holding the one present row that names it (a RET_CHECK: at    *)
(* most one), and only with none does it ask the backing filesystem        *)
(* (ParentOf). So for every directory object X the backing        *)
(* filesystem names, the cache holds at most one present row of X, and     *)
(* that row is in the directory the backing filesystem has X in: while    *)
(* serving, and in what recovery makes of every state a crash may leave.   *)
(* It follows from CacheNeverWrong and CrashSafe (a present row is the     *)
(* backing's, and the backing names X once); stated for what it says, as   *)
(* CrashRefines is.                                                        *)
(***************************************************************************)
Rows(d, X) == {x \in Names : d.dent[x] = X}
BParent(b, X) == DirOf(CHOOSE x \in Names : b.names[x] = X)
DotDotOK(d, b) ==
    \A X \in DirObjs :
        (\E x \in Names : b.names[x] = X) =>
            /\ Cardinality(Rows(d, X)) <= 1
            /\ \A x \in Rows(d, X) : DirOf(x) = BParent(b, X)
DotDotFollows ==
    /\ mode = "up" => DotDotOK(dbCur, bCur)
    /\ \A s \in dbOpts, t \in MetaCrash : DotDotOK(RecoverDirty(s), t)

\* Every rename that arrives replies (under FairSpec; MaxMutations bounds
\* the renames that can make its phase 1 wait).
RenameReplies ==
    \A p \in Procs : ps[p].kind = "rename" ~> ps[p].pc = "idle"

\* Recovery always terminates: the daemon always gets back to serving.
RecoveryTerminates == (mode # "up") ~> (mode = "up")

-----------------------------------------------------------------------------
(* Timely interrupts (step 22.5; the Interrupt section above).            *)

\* The most backing syscall steps that a request of this kind takes after its
\* interrupt arrives: its own, each of its names' probe, and for a listing the
\* population's read and the probe of one name, which is its entry.
Run(kind) ==
    CASE kind = "rename" -> 4
      [] kind \in {"create", "linkcreate", "fcreate", "readdirplus", "unlink"} -> 3
      [] kind \in {"attrchange", "erename", "fset", "readdir", "readdirmore"} -> 2
      [] OTHER -> 1

\* The bound, counted in work: after its interrupt arrives, a request takes
\* at most Run(kind) more backing syscalls before it replies. (In the code
\* InterruptSweepTest counts them, dcfs/dir_cache_fs_sweep_test.cc.)
\* (known_bugs/interrupted_listing_goes_on.) Without the kernel's lock another
\* request's mutation may make a name unknown again that a listing has
\* resolved, and take it away: two more for each, that name's probe and the
\* probe of another, which is then the entry. (And RecountedAt.)
InterruptBound ==
    \A p \in Procs :
        ps[p].nsys <= Run(ps[p].kind)
                      + IF ~KernelDirLock /\ ps[p].kind \in Listings
                        THEN 2 * muts ELSE 0

\* No request replies EINTR: a wait on a local disk ends for no signal (F3068).
\* (premise_never_eintr_test, on known_bugs/interrupt_undo.)
NeverEintr == \A p \in Procs : ps[p].rep.e # "EINTR"

\* No step from a pc of QuietPcs is counted, what CanArriveWhereItMatters
\* relies on (checked where the arrival is anywhere,
\* MC_interrupt_liveness.cfg). Not equal: a reply or a crash resets the
\* slot.
QuietStepsUncounted ==
    [][\A p \in Procs : ps[p].pc \in QuietPcs => ps'[p].nsys <= ps[p].nsys]_vars

\* An interrupted request eventually replies (or the daemon goes down with
\* it: a crash empties every slot). known_bugs/interrupt_not_replied.
InterruptedReplies == \A p \in Procs : ps[p].intr ~> ps[p].pc = "idle"

\* ... and a listing that is interrupted at an interruption point probes no
\* further name (known_bugs/interrupt_ignored).
InterruptActedOn ==
    [][\A p \in Procs :
         ps[p].intr /\ AtInterruptionPoint(ps[p]) => ~RNProbe(p)]_vars
=============================================================================
