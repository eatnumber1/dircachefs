\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE atime_fill_while_held ------------------------
(***************************************************************************)
(* Not the code: a record of F's attributes by another path than the last  *)
(* release while dcfs holds F (a refresh by handle: a population's probe,  *)
(* a getattr's refresh that read F before the open) records them current, *)
(* as if WriteAttrs did not keep an inode of Context::open_files unknown.  *)
(*                                                                         *)
(* Put in by FillF <- FillFWhileHeld. Expected: HeldUnknown is violated:  *)
(* a getattr of F (its row unknown) reads it, F is opened, the getattr's  *)
(* fill records what it read, current, while F is held. (FileExact is not *)
(* what catches it any more: the last release, or a start's late close    *)
(* after a crash, records over it.)                                        *)
(***************************************************************************)
EXTENDS MC

FillFWhileHeld(r) ==
    IF CanFillF(r.fsnap)
    THEN /\ Commit(FRecord(dbCur, r, TimeRecordable(r) /\ fm.writers = 0),
                   FALSE)
         /\ fm' = [fm EXCEPT !.lost = FALSE]
    ELSE UnchangedDB /\ UNCHANGED fm
=============================================================================
