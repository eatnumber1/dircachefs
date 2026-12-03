\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE merge_ignore_red ---------------------------
(***************************************************************************)
(* Known bug, not the code (BugIgnoreRed): the tool checks the merge's own *)
(* tests, which pass, and never reads the record of what is red on main.   *)
(* `aff` lands while t1, which it affects, is red. Expected:               *)
(* NoBlockedMerge is violated.                                             *)
(***************************************************************************)
EXTENDS MCmergegate
=============================================================================
