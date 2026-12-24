\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE gone_rows_unrowed_dir_ignored -------------------
(***************************************************************************)
(* Not the code: rule 2 decides past a directory that it sees and that the *)
(* cache has no row of.                                                    *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* as gone_rows_found_dir_not_asked, but B's re-read fails: B is asked, and*)
(* g seen in it, with no row; f's row goes, though g names it.             *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
