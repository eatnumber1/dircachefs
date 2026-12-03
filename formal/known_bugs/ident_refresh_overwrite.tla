\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE ident_refresh_overwrite -----------------------
(***************************************************************************)
(* cache::UpdateAttr (every WriteAttrs caller on a file row: the model's   *)
(* Refresh) writes an attribute statx's unknown birth time over the row's  *)
(* known one.                                                              *)
(*                                                                         *)
(* Put in by BtimeBugs = {"refresh_overwrite"}, on MC_ident_btime_drop.cfg *)
(* (row F332, case C2b; docs/plan/notes/btime-design-2026-11-02.md section *)
(* 5). Expected: Action property KnownBtimeKept is violated.               *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
