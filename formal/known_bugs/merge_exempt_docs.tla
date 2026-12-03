\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE merge_exempt_docs --------------------------
(***************************************************************************)
(* Known bug, not the code (BugExemptDocs): the tool exempts docs-only     *)
(* merges. `doc` affects t1, and lands while t1 is red. Expected:          *)
(* NoBlockedMerge is violated.                                             *)
(***************************************************************************)
EXTENDS MCmergegate
=============================================================================
