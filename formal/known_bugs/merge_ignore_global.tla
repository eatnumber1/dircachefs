\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE merge_ignore_global --------------------------
(***************************************************************************)
(* Known bug, not the code (BugIgnoreGlobal): the tool reads the record    *)
(* for the affected set only. `glob` changes a global input and affects no *)
(* test, and lands while t1 is red. Expected: NoBlockedMerge is violated.  *)
(***************************************************************************)
EXTENDS MCmergegate
=============================================================================
