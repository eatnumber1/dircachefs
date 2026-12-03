\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE rename_keeps_e_attrs -----------------------
(***************************************************************************)
(* P6-S7: phase 1 of a rename across D and E marks E dirty but leaves E's  *)
(* attributes known (cache::BeginRename marking only D's unknown). Put in  *)
(* by overriding MarkUnknownE with MarkDirtyOnlyE.                         *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: a rename of a in D to c in E     *)
(* ends with the refresh of E's attributes (known since); a rename of c    *)
(* back to a runs phase 1, which leaves them known, and its renameat2      *)
(* changes E: E's cached attributes are the ones from before it.           *)
(***************************************************************************)
EXTENDS MC
MarkDirtyOnlyE(d, names) ==
    IF names \cap ENames # {} THEN [d EXCEPT !.edirty = TRUE] ELSE d
=============================================================================
