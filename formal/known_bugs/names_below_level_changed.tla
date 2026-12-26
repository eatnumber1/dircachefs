\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE names_below_level_changed ---------------------
(***************************************************************************)
(* The mark of rule C says that metadata alone changed (1): a              *)
(* commit leaves a file's data unwritten, and its size with it.            *)
(*                                                                         *)
(* Put in by Level. Expected: ServedIsTrue is violated.                    *)
(***************************************************************************)
EXTENDS names_below
=============================================================================
