\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE late_requests_unmarked -----------------------
(***************************************************************************)
(* dcfs gives a directory its time back without the mark that a change     *)
(* has.                                                                    *)
(*                                                                         *)
(* Expected: RowsTrue is violated: a kill in it leaves nothing to note,    *)
(* and the next run records the directory from before it.                  *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
