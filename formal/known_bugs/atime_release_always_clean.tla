\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE atime_release_always_clean ---------------------
(***************************************************************************)
(* Not the code: the last release records what its statx read clean (no   *)
(* dirty mark, no guard event) whatever it read, not only when it is what *)
(* the cold open found current (ReleaseClean; spinup.tla's former          *)
(* "unknown on read" sketch recorded it so).                               *)
(*                                                                         *)
(* Put in by ReleaseClean <- ReleaseAlwaysClean. Expected: CrashSafe is    *)
(* violated: F opened, a read stamps its access time in the backing        *)
(* filesystem's memory, the release records it clean; a power loss before *)
(* the writeback takes the backing back to before the read while the      *)
(* cache keeps the read's access time, not dirty (cache ahead).            *)
(***************************************************************************)
EXTENDS MC

\* For ClearOnlyAfterSync's premise test (premise_clear_only_after_sync_file):
\* the last release's record, when the access time moved, clears F's mark
\* instead of making it atime-only.
ReleaseClearsMark(r, ok) ==
    /\ Commit(IF LastHold
              THEN [CloseRow(dbCur, r.rdVer, ok, FALSE)
                       EXCEPT !.fDirty = "no"]
              ELSE [FRecord(dbCur, r, FALSE)
                       EXCEPT !.fDirty = AtimeDirty(dbCur)], FALSE)
    /\ fm' = [fm EXCEPT !.held = @ - 1, !.seq = @ + 1,
                        !.lost = IF LastHold THEN FALSE ELSE @]

ReleaseAlwaysClean(r) == CanFillF(r.fsnap) /\ ~r.rdBad /\ LastHold
=============================================================================
