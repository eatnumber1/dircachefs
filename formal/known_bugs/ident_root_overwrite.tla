\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE ident_root_overwrite ------------------------
(***************************************************************************)
(* UpsertRoot writes a root probe's unknown birth time over the root row's *)
(* known one, so the next start after a swap has no birth time to refuse   *)
(* the other backing by.                                                   *)
(*                                                                         *)
(* Put in by BtimeBugs = {"root_overwrite"}, on                            *)
(* MC_ident_net_root_btime_drop.cfg (row F332, case C9b;                   *)
(* docs/plan/notes/btime-design-2026-11-02.md section 5). Expected:        *)
(* Invariant HandlesResolveToTheirObject is violated.                      *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
