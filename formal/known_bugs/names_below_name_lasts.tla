\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE names_below_name_lasts -----------------------
(***************************************************************************)
(* The kernel keeps the name of a file outside with no timeout, and a      *)
(* RENAME takes the timeout along to a place below.                        *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: KeptNamesTrue is violated.  *)
(***************************************************************************)
EXTENDS names_below
=============================================================================
