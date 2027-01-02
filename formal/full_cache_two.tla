\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE full_cache_two ---------------------------
(***************************************************************************)
(* The mark of full_cache.tla made again by one request while another      *)
(* opens the file and cannot record it (row F4256). README.md, "The full   *)
(* cache model".                                                           *)
(*                                                                         *)
(* In full_cache.tla the two never overlap. Here the request that makes    *)
(* the mark (DirCacheFS::RemakeMark) has a place of its own, `maker`, and  *)
(* each of its calls on the cache's disk is a step between which the open  *)
(* (FileHolds::HoldForReading), a release, a stat and a sync point run.    *)
(* `gone` is CacheMark::is_gone_: the removal is durable, so an open needs *)
(* none.                                                                   *)
(*                                                                         *)
(* The rule is the order of the mark: one at a time. Who makes the mark    *)
(* keeps an open that cannot be recorded out from before it looks for such *)
(* files until the mark is durable, and such an open keeps the maker out   *)
(* until it has noted its file.                                            *)
(*                                                                         *)
(* Its holder waits only for the cache's disk, and a maker for the         *)
(* database's write lock too: the maker in RowsSynced (MakeCacheDurable),  *)
(* Create and CreateSynced (CacheMark::Make), the open in TwoUnlink and    *)
(* TwoUnlinkSynced (CacheMark::Remove). So who has the write lock may not  *)
(* ask for the order: an open asks once the transaction of its record has  *)
(* failed and ended.                                                       *)
(***************************************************************************)
EXTENDS full_cache

CONSTANT
    \* What is done in place of the rule:
    \*  "the_rule";
    \*  "nothing": the code of today;
    \*  "look_again": the open notes its file before it removes the mark, and
    \*    the maker looks for such files again right before it makes it
    Exclusion
ASSUME Exclusion \in {"the_rule", "nothing", "look_again"}

VARIABLES
    maker,  \* "idle"; "looked": it found every file recorded; "recorded":
            \* the rows are durable; "making"; "made": not durably
    gone

twov == <<vars, maker, gone>>

TwoTypeOK ==
    /\ TypeOK /\ gone \in BOOLEAN
    /\ maker \in {"idle", "looked", "recorded", "making", "made"}
TwoInit == Init /\ maker = "idle" /\ gone = FALSE

Rule == Exclusion = "the_rule"
\* Whether the maker finds an open that is not recorded. With "look_again" it
\* finds one that is still removing the mark too: the file is noted before.
Found == unrec \/ (Exclusion = "look_again" /\ pc # "idle")

(* The open. *)
TwoOpenUnrecorded ==
    /\ Idle /\ ~open /\ MayFail /\ (held => unrec)
    /\ Rule => maker = "idle"
    /\ IF gone THEN Opened(TRUE) /\ UNCHANGED pc
       ELSE pc' = "opening" /\ UNCHANGED <<open, held, unrec>>
    /\ UNCHANGED <<atime, db, mark, full, mode, dead, keep, count, lost, spell,
                   needless, late, maker, gone>>
TwoUnlink == Unlink /\ UNCHANGED <<maker, gone>>
TwoUnlinkSynced == UnlinkSynced /\ gone' = TRUE /\ UNCHANGED maker

(* The maker. *)
MakerKeeps == UNCHANGED <<atime, full, mode, pc, open, held, unrec, dead, keep,
                          count, lost, needless>>
Look ==
    /\ mode = "up" /\ maker = "idle" /\ maker' = "looked"
    /\ ~mark.now /\ db.now.version = 1 /\ ~full /\ ~Found /\ ~keep
    /\ Rule => pc = "idle"
    /\ MakerKeeps /\ UNCHANGED <<db, mark, spell, late, gone>>
RowsSynced ==
    /\ maker = "looked" /\ maker' = "recorded"
    /\ CommitSync(db.now) /\ late' = FALSE
    /\ MakerKeeps /\ UNCHANGED <<mark, spell, gone>>
\* From here on an open has to remove the mark, be it there yet or not.
Begin ==
    /\ maker = "recorded"
    /\ IF Exclusion = "look_again" /\ Found
       THEN maker' = "idle" /\ UNCHANGED gone
       ELSE maker' = "making" /\ gone' = FALSE
    /\ MakerKeeps /\ UNCHANGED <<db, mark, spell, late>>
Create ==
    /\ maker = "making"
    /\ \/ mark' = [mark EXCEPT !.now = TRUE] /\ maker' = "made"
       \/ MayFail /\ maker' = "idle" /\ UNCHANGED mark
    /\ MakerKeeps /\ UNCHANGED <<db, spell, late, gone>>
CreateSynced ==
    /\ maker = "made" /\ maker' = "idle"
    /\ mark' = [mark EXCEPT !.disk = mark.now]
    /\ spell' = ~mark.now
    /\ MakerKeeps /\ UNCHANGED <<db, late, gone>>

TwoNext ==
    \/ /\ \/ DiskFlush \/ SourceFlush \/ Fill \/ Free \/ Read \/ DeadEnds
          \/ OpenRecorded \/ Release \/ Retry \/ Stat \/ Sync
          \/ Start \/ Upgrade \/ DeadGone
       /\ UNCHANGED <<maker, gone>>
    \/ TwoOpenUnrecorded \/ TwoUnlink \/ TwoUnlinkSynced
    \/ Look \/ RowsSynced \/ Begin \/ Create \/ CreateSynced
    \/ (Crash \/ PowerLoss) /\ maker' = "idle" /\ gone' = FALSE
TwoSpec == TwoInit /\ [][TwoNext]_twov

\* Reach witness, expected violated: with the rule an open comes between two
\* steps of the maker all the same, one that is recorded: RowsSynced leaves no
\* hold that is not on the disk.
OpenBesideMakerUnreached ==
    ~(maker = "made" /\ open /\ db.now.hold /\ ~db.disk.hold)
=============================================================================
