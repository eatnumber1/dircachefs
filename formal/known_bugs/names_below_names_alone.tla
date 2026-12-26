\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE names_below_names_alone ----------------------
(***************************************************************************)
(* A file's number of links as it was read, though not all its names are   *)
(* known: once dcfs has removed its link below, it looks as if it had been *)
(* known to be outside before.                                             *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: ServedIsTrue is violated.   *)
(***************************************************************************)
EXTENDS names_below
=============================================================================
