\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE rename_e_not_dirty ------------------------
(***************************************************************************)
(* P6-S7: phase 1 of a rename across D and E makes E's attributes unknown  *)
(* but does not mark E dirty (cache::BeginRename inserting D's dirty row   *)
(* alone). Put in by overriding MarkUnknownE with MarkUnknownNotDirtyE.    *)
(*                                                                         *)
(* Expected: CrashSafe is violated: a rename of a in D to c in E runs      *)
(* phase 1 (E's row unknown, E clean), its renameat2 and phase 3 (c -> o1  *)
(* in E); a power loss may keep phase 3 and lose the renameat2, and        *)
(* recovery, E being clean, keeps c -> o1, which the backing does not      *)
(* have.                                                                   *)
(***************************************************************************)
EXTENDS MC
MarkUnknownNotDirtyE(d, names) ==
    IF names \cap ENames # {}
    THEN [d EXCEPT !.eattrValid = FALSE, !.eattr = 0]
    ELSE d
=============================================================================
