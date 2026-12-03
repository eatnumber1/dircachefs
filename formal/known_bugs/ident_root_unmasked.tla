\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE ident_root_unmasked -------------------------
(***************************************************************************)
(* UpsertRoot stores a poisoned root statx's dummy in the root row.        *)
(*                                                                         *)
(* Put in by BtimeBugs = {"root_raw"}, on MC_ident_net_root_btime_drop.cfg *)
(* (row F332, case C9a; docs/plan/notes/btime-design-2026-11-02.md section *)
(* 5). Expected: Invariant RootBtimeIsTheRoots is violated.                *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
