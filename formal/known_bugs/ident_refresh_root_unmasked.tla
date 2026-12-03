\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE ident_refresh_root_unmasked ---------------------
(***************************************************************************)
(* A WriteAttrs of the root row (RefreshAttrs of the root, through         *)
(* OpenRoot: the model's RefreshRoot) stores a poisoned statx's dummy.     *)
(*                                                                         *)
(* Put in by BtimeBugs = {"refresh_raw"}, on                               *)
(* MC_ident_net_root_btime_drop.cfg (row F332, case C9d;                   *)
(* docs/plan/notes/btime-design-2026-11-02.md section 5). Expected:        *)
(* Invariant RootBtimeIsTheRoots is violated.                              *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
