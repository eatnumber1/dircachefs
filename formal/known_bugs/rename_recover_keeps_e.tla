\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE rename_recover_keeps_e ----------------------
(***************************************************************************)
(* P6-S7: recovery forgets the rows of a dirty D and keeps those of a      *)
(* dirty E (cache::RecoverDirty clearing E's mark and nothing it covers).  *)
(* Put in by overriding RecoverE with RecoverKeepsE.                       *)
(*                                                                         *)
(* Expected: DotDotFollows is violated: a rename moves the directory o1    *)
(* from a in D to c in E: phase 1 (D and E dirty), its renameat2 and phase *)
(* 3 (c -> o1 in E); a power loss may keep phase 3 and lose the renameat2  *)
(* (the backing keeps o1 in D): recovery forgets D's rows and keeps E's,   *)
(* so ParentOf(o1) answers E.                                              *)
(***************************************************************************)
EXTENDS MC
RecoverKeepsE(d) == [d EXCEPT !.edirty = FALSE]
=============================================================================
