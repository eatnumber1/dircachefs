\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE FullCacheInd ----------------------------
(***************************************************************************)
(* The full cache model (full_cache.tla) by induction, for any number of   *)
(* reads, crashes and fills, from a cache with or without a mark.          *)
(* README.md, "The proofs by induction".                                   *)
(***************************************************************************)
EXTENDS full_cache, Apalache
\* Every value of the model's bounds, and no known bug.
CInit == MaxReads \in Nat /\ MaxDowns \in Nat /\ MaxFills \in Nat
         /\ InitVersion \in {0, 1} /\ Bugs = {}
\* The same with one of the known bugs, under which the step must fail.
CBug == MaxReads \in Nat /\ MaxDowns \in Nat /\ MaxFills \in Nat
        /\ InitVersion \in {0, 1} /\ Bugs = {"mark_early"}
\* What Any assumes of the two strings. Ind has it too: a value that the model
\* gained and that is not here then fails the step.
Modes == {"up", "down", "start"}
Pcs == {"idle", "opening", "unlinked", "recorded", "made"}
Strings == mode \in Modes /\ pc \in Pcs
\* Any state of the right shape (Gen: a value the solver chooses).
Any == /\ atime = Gen(1) /\ db = Gen(1) /\ mark = Gen(1) /\ count = Gen(1)
       /\ mode \in Modes /\ pc \in Pcs
       /\ full \in BOOLEAN /\ open \in BOOLEAN /\ held \in BOOLEAN
       /\ unrec \in BOOLEAN /\ dead \in BOOLEAN /\ keep \in BOOLEAN
       /\ lost \in BOOLEAN /\ spell \in BOOLEAN /\ needless \in BOOLEAN
       /\ late \in BOOLEAN
\* The database as the daemon sees it, and as a power loss leaves it.
N == db.now
K == db.disk
\* What a daemon that is not up has in memory.
Memory == /\ mode # "up" => pc = "idle" /\ ~open /\ ~held /\ ~unrec
          /\ mode = "down" => ~keep
          /\ (open \/ unrec) => held
\* What holds between two calls of the disk.
Pc == /\ pc = "opening" => ~open /\ (held => unrec)
      /\ pc = "unlinked" => ~open /\ (held => unrec) /\ ~mark.now
      /\ pc = "recorded" => ~unrec /\ ~keep /\ ~mark.now
      /\ pc = "made" => ~unrec /\ ~keep /\ mark.now
Version == /\ N.version = K.version
           /\ mode = "up" => N.version = 1
           /\ mode = "start" => N.version = 0
           /\ N.version = 0 => /\ N = K /\ N.valid
                               /\ ~N.dirty /\ ~N.hold /\ ~N.owed
                               /\ N.at = atime.now /\ atime.now = atime.disk
                               /\ ~dead /\ ~keep /\ ~spell /\ ~lost /\ ~late
\* Without a spell the mark is there, durably.
MarkSpell == N.version = 1 /\ ~spell => mark.now /\ mark.disk
\* A held row is not known.
HoldUnknown == (N.hold => ~N.valid) /\ (K.hold => ~K.valid)
HeldRecorded == held /\ ~unrec => N.hold
KeepUnknown == keep => ~N.valid /\ (N.hold \/ N.owed)
\* A dead reader is known of: by the hold, or by the mark that is gone.
DeadKnown == dead => /\ N.hold \/ (~mark.now /\ ~mark.disk)
                     /\ mode # "down" => keep
\* A known row that is not dirty is no newer than the disk.
CleanDurable == \A d \in {N, K} : d.valid /\ ~d.dirty => d.at <= atime.disk
OwedUnknown == \A d \in {N, K} : d.owed /\ d.valid => d.dirty
\* An access time not on the disk is accounted for.
Unsynced == atime.now # atime.disk =>
              N.dirty \/ N.owed \/ N.hold
              \/ (~mark.now /\ ~mark.disk /\ (mode = "down" \/ unrec))
Recorded == pc \in {"recorded", "made"} => N = K /\ ~late
HoldHeld == N.hold => held \/ keep \/ mode = "down"
LateNoMark == late => ~mark.now /\ ~mark.disk
Order == /\ atime.disk <= atime.now
         /\ N.valid /\ mode # "down" => N.at <= atime.now
         /\ atime.now <= count.reads
\* Where a known row may be wrong.
RowNow == N.valid /\ ~lost /\ N.at # atime.now =>
             \/ ~mark.now /\ ~mark.disk /\ (unrec \/ mode = "down")
             \/ N.dirty /\ mode = "down"
\* Where the row a power loss leaves may be wrong.
DiskRow == K.valid /\ K.at # atime.disk =>
             K.dirty \/ (~mark.now /\ ~mark.disk) \/ lost
             \/ (~unrec /\ ~late /\ N # K /\ K.at < atime.disk)
\* The invariants of MC_full_cache.cfg.
Safe == RowTrue /\ NoNeedlessForget /\ UnrecordedHasNoMark
Ind ==
    /\ TypeOK /\ Strings /\ Safe /\ Memory /\ Pc /\ Version /\ MarkSpell
    /\ HoldUnknown /\ HeldRecorded /\ KeepUnknown /\ DeadKnown /\ Order
    /\ RowNow /\ DiskRow /\ LateNoMark /\ HoldHeld /\ CleanDurable
    /\ OwedUnknown /\ Unsynced /\ Recorded
IndInit == Any /\ Ind
=============================================================================
