\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE ident_root_no_btime -------------------------
(***************************************************************************)
(* The start's root check ignores the birth time, so a backing swapped in  *)
(* with the same root inode number, generation and handle (SameIdentity)   *)
(* but another root birth time is accepted.                                *)
(*                                                                         *)
(* Put in by BtimeBugs = {"root_no_btime"}, on MC_ident_net_root_btime.cfg *)
(* (row F332, case C7; docs/plan/notes/btime-design-2026-11-02.md section  *)
(* 5). Expected: Invariant HandlesResolveToTheirObject is violated.        *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
