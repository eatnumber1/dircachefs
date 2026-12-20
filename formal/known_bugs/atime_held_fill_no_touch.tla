\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE atime_held_fill_no_touch ----------------------
(***************************************************************************)
(* Not the code: the last release's record (FillReleasedAttrs) of what    *)
(* its statx read, when the reads moved F's access time, marks the row     *)
(* dirty but does not advance F's guard (MarkAtimeDirty's touch). The      *)
(* backing filesystem writes a read's access time back lazily; only a      *)
(* later syncfs makes it durable, and the touch is what keeps a row        *)
(* recorded after a sync point's snapshot from being cleared by it.        *)
(*                                                                         *)
(* Put in by HeldFillMark <- HeldFillMarkNoTouch. Expected: CrashSafe is  *)
(* violated: F's row is dirty when a sync point takes its snapshot; F is   *)
(* opened, read, and released, the release recording the read's access     *)
(* time with the mark (already there) and no touch; the sync point, seeing *)
(* F's guard unmoved since its snapshot, clears the row. Its syncfs came   *)
(* before the read: a power loss now may take the backing filesystem back  *)
(* to before the read while the cache keeps its access time, not dirty     *)
(* (cache ahead).                                                          *)
(***************************************************************************)
EXTENDS MC

HeldFillMarkNoTouch(r, ok) ==
    /\ Commit(IF LastHold
              THEN [CloseRow(dbCur, r.rdVer, ok, FALSE)
                       EXCEPT !.fattrBad = ok /\ r.rdBad]
              ELSE [FRecord(dbCur, r, FALSE)
                       EXCEPT !.fDirty = AtimeDirty(dbCur)], FALSE)
    /\ fm' = [fm EXCEPT !.held = @ - 1,
                        !.lost = IF LastHold THEN FALSE ELSE @]
=============================================================================
