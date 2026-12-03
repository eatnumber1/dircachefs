\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE rename_e_fill_unguarded ---------------------
(***************************************************************************)
(* P6-S7: RefreshAfterRename's fill of E's attributes ignores E's guard:   *)
(* it records the statx it took even when a mutation of E began or ended   *)
(* after its snapshot. Put in by overriding EFillAllowed with AnyEFill.    *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: a rename of a in D to c in E     *)
(* stats E for its refresh; a rename of c back to a runs phase 1 (a        *)
(* mutation of E in flight); the first records E's attributes from its     *)
(* statx; the second's renameat2 changes E: E's cached attributes are not  *)
(* the backing's.                                                          *)
(***************************************************************************)
EXTENDS MC
AnyEFill(s) == TRUE
=============================================================================
