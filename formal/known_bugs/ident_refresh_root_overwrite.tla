\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE ident_refresh_root_overwrite --------------------
(***************************************************************************)
(* A WriteAttrs of the root row (the model's RefreshRoot) writes a root    *)
(* statx's unknown birth time over the root row's known one.               *)
(*                                                                         *)
(* Put in by BtimeBugs = {"refresh_overwrite"}, on                         *)
(* MC_ident_net_root_btime_drop.cfg (row F332, case C9e;                   *)
(* docs/plan/notes/btime-design-2026-11-02.md section 5). Expected: Action *)
(* property KnownRootBtimeKept is violated.                                *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
