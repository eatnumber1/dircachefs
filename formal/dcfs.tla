\* SPDX-License-Identifier: MIT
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
Correct(d, b) ==
    /\ \A n \in Names : NameOK(d, b, n)
    /\ AttrOK(d, b) /\ EAttrOK(d, b) /\ FileOK(d, b) /\ FDentOK(d, b)

\* "No cache ahead (or behind)": while the daemon serves, everything the
\* cache could serve agrees with the backing filesystem right now --
\* including after any crash and recovery.
CacheNeverWrong == mode = "up" => Correct(dbCur, bCur)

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
    CASE ps[p].pc \in {"C_sys", "C_probe", "C_rec", "C_fail"} -> {ps[p].n}
      [] ps[p].pc \in {"U_sys", "U3", "U_fail"} -> {ps[p].n}
      [] ps[p].pc \in {"R_sys", "R3", "R_fail"} -> {ps[p].n, ps[p].m}
      [] OTHER -> {}
\* ... and an attribute change's: D's attributes, until its End.
AttrsMutated(p) == MutatedNames(p) # {} \/ ps[p].pc \in {"A_sys", "A3"}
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
            /\ ps[p].pc \in {"FS_sys", "FS_end"} => ~dbCur.fValid
            /\ ps[p].pc \in {"FC_sys", "FC_probe", "FC_rec", "FC_fail"} =>
                 dbCur.fDent = "unknown" /\ ~dbCur.attrValid

\* Whatever a crash leaves of the two disks right now, startup recovery
\* turns it into a correct cache. (Stronger than CacheNeverWrong after an
\* actual crash: it is checked in every state, for every possible crash;
\* of the backing filesystem, every state of the metadata the regime lets
\* a power loss leave: MetaCrash.)
CrashSafe == \A s \in dbOpts, t \in MetaCrash : Correct(RecoverDirty(s), t)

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

\* clean_shutdown = 1 is only ever durable with an empty dirty set.
CleanMeansNoDirty ==
    \A s \in dbOpts : s.clean => ~s.dirty /\ s.fDirty = "no" /\ ~s.edirty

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

\* The fill guards are balanced: a mutation is in flight on D (inflight)
\* exactly while some request is between its phase 1 and its End
\* (Mutation::End releases it on every path, an interrupt's included).
GuardsBalanced ==
    /\ inflight = Cardinality({p \in Procs : ps[p].mseq # 0})
    \* F's guard (step 23.11: the audit's G17), its setattrs'.
    /\ fm.inflight = Cardinality({p \in Procs :
                                     ps[p].pc \in {"FS_sys", "FS_end"}})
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
\* ProbeRecoveredRows (ListDirty's mutations_only) probes it and deletes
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

CrashStep == crashes' # crashes

\* (i) Every change of the backing filesystem a mark covers comes when every
\* database state a crash may leave has that inode dirty for a mutation
\* (F: or no row of F); an access time when F's mark is at least committed.
DirtyBeforeChange ==
    [][~CrashStep =>
         /\ CoverPartD(bCur') # CoverPartD(bCur) => \A s \in dbOpts : s.dirty
         /\ CoverPartE(bCur') # CoverPartE(bCur) =>
              \A s \in dbOpts : s.edirty
         /\ CoverPartF(bCur') # CoverPartF(bCur) =>
              \A s \in dbOpts : ~s.fRow \/ s.fDirty = "mut"
         /\ AtimePartF(bCur') # AtimePartF(bCur) =>
              ~dbCur.fRow \/ dbCur.fDirty # "no"
      ]_vars

\* (ii) A mark goes (or F's mutation mark becomes atime-only) only when
\* nothing it covers is unsynced and nothing of the inode is in flight;
\* F's whole mark only when its access time is synced too and F is not
\* open. (F's clauses while F has a row: the mark of a row the start's
\* probe deleted covers nothing, and a create of F after that is, in the
\* code, a new inode with a row of its own; the model reuses F.)
UnsyncedPart(part(_)) == \E i \in 1..Len(bSeq) : part(bSeq[i]) # part(bCur)
ClearOnlyAfterSync ==
    [][~CrashStep =>
         /\ dbCur.dirty /\ ~dbCur'.dirty =>
              ~UnsyncedPart(CoverPartD) /\ inflight = 0
         /\ dbCur.edirty /\ ~dbCur'.edirty =>
              ~UnsyncedPart(CoverPartE) /\ ge.inflight = 0
         /\ dbCur.fRow /\ dbCur.fDirty = "mut" /\ dbCur'.fDirty # "mut" =>
              /\ ~UnsyncedPart(CoverPartF) /\ ~UnsyncedPart(FNamePartF)
              /\ fm.inflight = 0
         /\ dbCur.fRow /\ dbCur.fDirty # "no" /\ dbCur'.fDirty = "no" =>
              /\ ~UnsyncedPart(CoverPartF) /\ ~UnsyncedPart(AtimePartF)
              /\ fm.inflight = 0 /\ fm.held = 0
      ]_vars

\* (iii) Recovery forgets everything a dirty inode's records hold: D's
\* names, F's name, D's attributes; F's attributes and its dentry; E's
\* names and attributes.
RecoveryForgetsDirty ==
    \A s \in dbOpts :
        LET r == RecoverDirty(s) IN
        /\ s.dirty => /\ \A n \in DNames : ReadState(r, n) = Unknown
                      /\ ~r.attrValid /\ r.fDent = "unknown"
        /\ s.fDirty # "no" => ~r.fValid /\ r.fDent # "present"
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
                  IF r = Unknown THEN b.names[n]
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
         \/ GetattrFill(p) \/ CreatePhase3(p) \/ CreateFill(p)
         \/ UnlinkPhase3(p) \/ UnlinkFill(p) \/ RenamePhase3(p)
         \/ RenameFill(p) \/ RenameFillE(p) \/ AttrChangeFill(p)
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
\* kernel's reads, FRead: the effect points of those.)
BackingAtSyscall ==
    [][(Serving /\ bCur' # bCur)
         => SyscallStep \/ FRead \/ \E p \in Procs : FileSetSyscall(p)]_vars

\* The cache learns (a name it did not know, or D's attributes) only at a
\* commit of what a request read; that changes nothing anyone sees
\* (EffectAtSyscall).
CacheLearnsAtCommit ==
    [][(Serving /\ (Known(dbCur').names \ Known(dbCur).names # {}
                    \/ (Known(dbCur').attrs /\ ~Known(dbCur).attrs)
                    \/ (Known(dbCur').eattrs /\ ~Known(dbCur).eattrs)))
         => CommitStep]_vars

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
QK(x) == IF x.k \in {"found", "neg"} THEN "entry" ELSE x.k
QueryKinds(k) ==
    CASE k \in {"lookup", "unlink", "rename"} -> {"entry"}
      [] k = "getattr" -> {"attr"}
      [] k = "readdir" -> {"list"}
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
      [] r.eff # None -> v.e = r.eff /\ v.a = {}
      \* A sync point whose backing step failed replies EIO (step 25.28f).
      [] r.kind \in SyncKinds ->
           v.e = (IF r.fail = {} THEN "ok" ELSE "EIO") /\ v.a = {}
      [] OTHER ->
           /\ v.a # {} /\ v.a \subseteq Window(r)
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
\* (`fyoung`). It holds with WrittenFileSync = "fsync", with "aged" when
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
              /\ dbCur'.fDirty = "mut" => ps[p].fyoung]_vars

\* Step 25.28f: a periodic sync point starts only for a row its steps
\* can clear: D's or E's (every arm has a step for them), or F's row of a
\* mutation, or F's access-time row past the dirtytime expiry, if the
\* steps it takes cover it (CoversF). With no row at all one may start, as
\* it always could: it changes nothing. A row of F no step of the point
\* covers ("keep" on arm A; on arm C a row with a write in it and no
\* flushoncommit) waits for a client's sync and drives no point.
PeriodicPointHasWork ==
    [][\A p \in Procs :
         (ps[p].pc = "idle" /\ ps'[p].pc = "S2" /\ ps'[p].kind = "sync")
           => \/ dbCur.dirty \/ dbCur.edirty \/ dbCur.fDirty = "no"
              \/ /\ dbCur.fDirty = "mut" \/ fm.expired
                 /\ CoversF(ps'[p], ps'[p].steps)]_vars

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
\* open's, OpenMark; a held fill's, HeldFillMark; FillF's and FLCommit's
\* while F is held; FCRec's and FCMark's), or a fill that records F's newer
\* attributes after an earlier power loss dropped the mark (fm.lost, which
\* that fill resets at its commit, not at its durable point:
\* MC_borndirty.cfg, a power loss, recovery, then a lookup's fill). The
\* crash state's row is behind in the access time only, and some database
\* state a crash may leave holds F's mark or F's newer attributes; or
\* fm.lost. Its window runs from the mark's commit to the cache's next
\* durable point (CacheDurable, or a kSync commit) after the commit that
\* brings the row up to date, which no sync point's choice moves: "aged"
\* moves when F's row is cleared, not when the cache is durable.
\* known_bugs/sync_mark_no_allowance takes it away.
AtimeMarkDropped(s, t) ==
    \/ fm.lost
    \/ /\ t.fs <= s.fAttr
       /\ \E s2 \in dbOpts :
            /\ s2.fRow
            /\ \/ s2.fDirty # "no"
               \/ s2.fValid /\ s2.fAttr > s.fAttr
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
             ~UnsyncedPart(CoverPartF) /\ ~UnsyncedPart(FNamePartF)

\* Step 25.28f: F's row's written bit is a mutation row's, in every state
\* a crash may leave, and the cache's row has it whenever a write of F is
\* not yet written back (FWritePending): what the code reads in place of
\* the page cache covers every write, the fast path's too.
WrittenBitSound ==
    /\ \A s \in dbOpts : s.fWritten => s.fDirty = "mut"
    /\ FWritePending => dbCur.fWritten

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
\* waits to resolve again (Phase1Refusal), or replies EAGAIN (ReplyEagain);
\* on its way or after a wait for a listing (M_blocked).
Refused(p) ==
    /\ Serving /\ ps[p].pc \in {"U1", "R1", "M_blocked"}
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
\* it: an answer its backing syscall never gives (ReplyEagain,
\* dcfs_ns_reads.tla, has the basis for each kind). On the
\* reply step: the VIEW forgets an idle slot's reply (IdleView), so an
\* invariant over it could miss one. (TLC finds the action of a property
\* only through definitions with no parameters: hence two properties.)
NotRefusedStep(k) ==
    \A p \in Procs :
      (Serving /\ ps[p].pc # "idle" /\ ps[p].kind = k /\ ps'[p].pc = "idle")
        => ps'[p].rep.e # "EAGAIN"
RenameNeverRefused == [][NotRefusedStep("rename")]_vars
UnlinkNeverRefused == [][NotRefusedStep("unlink")]_vars
\* A readdir's or readdirplus's listing that could not be recorded
\* (ListingRefusal) does not make it reply EAGAIN either (followups row
\* F818).
ReaddirNeverRefused ==
    [][NotRefusedStep("readdir") /\ NotRefusedStep("readdirplus")]_vars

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
\* is interrupted).
RenameErrorAtomic ==
    [][Serving =>
         \A p \in Procs :
           /\ (ps'[p].kind = "rename" /\ ps'[p].eff \notin {None, "ok"})
                => \A x \in {ps'[p].n, ps'[p].m} :
                     Observed(dbCur', bCur').names[x] = bCur'.names[x]
           /\ (ps[p].kind = "rename" /\ ps[p].eff \notin {None, "ok"}
               /\ ps'[p].pc = "idle")
                => ps'[p].rep.e \in {ps[p].eff, "EINTR"}]_vars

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
(* dcfs answers a directory's `..` from the cache: cache::ParentOf is the  *)
(* directory holding the one present row that names it (a RET_CHECK: at    *)
(* most one), and only with none does it ask the backing filesystem        *)
(* (backing::ParentOf). So for every directory object X the backing        *)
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

\* Every readdir and readdirplus that arrives replies (F818, under
\* FairSpec): its wait (RD_wait) ends. MaxMutations bounds the mutations
\* that can make it wait. Without the wait's hold on new mutations of D
\* (foreman Brooks's ruling, option (a)), an endless stream of them can
\* starve it (limitations/readdir_retry_defeated); with the hold, an
\* endless stream of listings and mutations still can, from three slots
\* (limitations/listing_hold_defeated.cfg). Under the merge
\* (ListingMerges) nothing waits (NothingWaits) and a readdir populates
\* once, so no bound on the mutations is needed: it holds even beside a
\* create whose syscall never comes (MC_merge_hung.cfg).
ReaddirReplies ==
    \A p \in Procs :
        ps[p].kind \in {"readdir", "readdirplus"} ~> ps[p].pc = "idle"

\* Every mutation of D that arrives replies (F818, under FairSpec), with a
\* stream of listings that is not bounded: a wait for a listing that
\* holds mutations back (M_blocked) ends once that listing has recorded,
\* and the mutation starts (MutationStart). MaxMutations bounds the
\* mutations, not the listings. Checked with two slots
\* (MC_readdir_liveness.cfg); from four, an endless stream of listings
\* and mutations can keep the listing it waits for waiting
\* (limitations/blocker_hold_defeated.cfg). Under the merge no mutation
\* waits for a listing, but each population takes the daemon's thread,
\* so a stream of listings can starve a mutation's phase 3 under weak
\* fairness (limitations/merge_weak_fairness.cfg); it holds under
\* StrongFairSpec (MC_merge_liveness*.cfg).
DMutationKinds == EntriesKinds \cup {"attrchange", "drename"}
MutationReplies ==
    \A p \in Procs : ps[p].kind \in DMutationKinds ~> ps[p].pc = "idle"

\* The ruling's option (a) as modelled (F818). A listing begins to hold
\* mutations of D back only as it waits (RD_wait), which it does only
\* once its listing could not be recorded: one that finds no mutation in
\* flight records and holds nothing back.
HoldBeginsOnlyAtAWait ==
    [][\A p \in Procs :
         (~ps[p].hold /\ ps'[p].hold) => ps'[p].pc = "RD_wait"]_vars
\* A mutation waits (M_blocked) only for a listing that holds; once that
\* listing stops (`by` None), nothing but its own steps keeps it waiting.
WaitsOnlyForAHold ==
    \A p \in Procs :
        (ps[p].pc = "M_blocked" /\ ps[p].by # None) => ps[ps[p].by].hold

\* Reach witnesses of the wait for a listing (each expected to be
\* violated, the trace being the witness): a mutation starts after its
\* wait (MC_readdir_liveness.cfg's bounds); and one starts while another
\* listing still holds, having waited for one listing only
\* (MC_listing_hold_reach.cfg, three slots).
BlockedStartUnreached == [][\A p \in Procs : ~BlockedStart(p)]_vars
StartPastAHoldUnreached ==
    [][\A p \in Procs : ~(BlockedStart(p) /\ Holding # {})]_vars

\* F818, the merge (ListingMerges, dcfs_base.tla), beside option (a).
\* Nothing waits: no listing for a mutation of D (RD_wait), no mutation
\* for a listing (M_blocked), whatever the bounds; a readdir's steps are
\* its arrival, one population and its reply, each enabled whenever the
\* daemon's thread is free.
NothingWaits ==
    \A p \in Procs : ps[p].pc \notin {"RD_wait", "M_blocked"}
\* A population records its listing whenever D's epoch has not moved
\* since its snapshot: no guard event of D refuses it (CanFill no longer
\* does), only the names a mutation changed since are left out.
ListingNeverRefused ==
    [][\A p \in Procs :
         (PopulateCommit(p) /\ dbCur.epoch = ps[p].esnap)
           => dbCur'.complete]_vars
\* The merge's reach witness (expected violated, the trace being the
\* witness: MC_merge_reach.cfg): a population that read name x present
\* records its listing after a create of x that was in flight at its
\* snapshot (`rdBusy`; x absent when the run began, so the read came after
\* the create's syscall) and an unlink of x that began after it (`nseq`)
\* have both recorded and ended; the record leaves x absent, as the
\* backing filesystem has it, and marks D complete. Recording what the
\* listing read would bring x back (known_bugs/listing_merge_unguarded);
\* ListingMayRecord skips it.
ListingAfterCreateAndUnlinkUnreached ==
    [][\A p \in Procs, x \in DNames :
         ~(/\ PopulateCommit(p) /\ ps[p].rdList[x] # NoObj
           /\ x \in ps[p].rdBusy /\ nseq[x] > ps[p].snap
           /\ BusyNames = {} /\ bCur.names[x] = NoObj
           /\ dbCur'.dent[x] = Absent /\ dbCur'.complete)]_vars

\* Recovery always terminates: the daemon always gets back to serving.
RecoveryTerminates == (mode # "up") ~> (mode = "up")

-----------------------------------------------------------------------------
(* Timely interrupts (step 22.5; the Interrupt section above).            *)

\* The longest run of backing syscall steps with no interruption point
\* between them that a request of this kind can take after its interrupt
\* arrives (the Interrupt section above lists each run).
Run(kind) ==
    CASE kind = "create" -> 2
      [] kind \in {"linkcreate", "unlink", "rename", "attrchange", "drename",
                   "fcreate", "fset", "frelease", "readdirplus"} -> 1
      [] OTHER -> 0

\* The bound, counted in work: after its interrupt arrives, a request takes
\* at most Run(kind) more backing syscalls before it replies. The known
\* bugs: without the interruption point before a create's syscall the
\* create takes 3 (known_bugs/interruption_point_removed_create), without
\* an unlink's the unlink 2 (..._unlink). An interruption point with no
\* syscall step after it before the reply or the next one, PD_commit's,
\* is invisible to any count of the model's syscalls: in the code it is
\* the one between probe batches, which bounds a population's probes
\* (InterruptSweepTest in dcfs/dir_cache_fs_test.cc counts them).
InterruptBound == \A p \in Procs : ps[p].nsys <= Run(ps[p].kind)

\* ... and none before an interruption point it reaches: there the
\* interrupt is acted on at once, so a request that is at one with its
\* interrupt arrived has taken no backing syscall since.
InterruptPrompt ==
    \A p \in Procs : ps[p].intr /\ ps[p].pc \in InterruptPcs => ps[p].nsys = 0

\* No step from a pc of QuietPcs is counted, what CanArriveWhereItMatters
\* relies on (checked where the arrival is anywhere,
\* MC_interrupt_liveness.cfg). Not equal: a reply or a crash resets the
\* slot.
QuietStepsUncounted ==
    [][\A p \in Procs : ps[p].pc \in QuietPcs => ps'[p].nsys <= ps[p].nsys]_vars

\* An interrupted request eventually replies (or the daemon goes down with
\* it: a crash empties every slot). known_bugs/interrupt_not_replied.
InterruptedReplies == \A p \in Procs : ps[p].intr ~> ps[p].pc = "idle"

\* ... and one at an interruption point replies EINTR: the interruption
\* point acts on the interrupt, rather than going on to the syscall
\* (known_bugs/interrupt_ignored). Read from the reply ghost (`rep`),
\* unless the daemon went down first. At PD_commit, the code's checks
\* between probe batches only.
InterruptActedOn ==
    \A p \in Procs :
        (ps[p].intr /\ ps[p].pc \in InterruptPcs)
            ~> (ps[p].pc = "idle" /\ (ps[p].rep.e = "EINTR" \/ mode # "up"))
=============================================================================
