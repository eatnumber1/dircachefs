\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE gone_rows_link_not_counted --------------------
(***************************************************************************)
(* Not the code: a LINK's phase 1 leaves the recorded link count as it was.*)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* f, an O_TMPFILE file, is linked at a; crash before phase 3; its count   *)
(* still says 0, and the start's sweep takes its row, though a names it    *)
(* (or: a second link not recorded, and the first one's removal counted    *)
(* off).                                                                   *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
