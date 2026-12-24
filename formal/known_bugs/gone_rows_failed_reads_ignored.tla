\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE gone_rows_failed_reads_ignored ------------------
(***************************************************************************)
(* Not the code: the start decides though a read of it failed.             *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated:  *)
(* an unlink of f fails, and its name stays unknown; a sync point, then    *)
(* another mutation of f; crash; the backing cannot read f, and the re-read*)
(* of its name fails: f's row goes.                                        *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
