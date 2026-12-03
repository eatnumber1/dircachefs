\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE ident_refresh_unmasked -----------------------
(***************************************************************************)
(* cache::UpdateAttr (the model's Refresh) stores a poisoned statx's dummy *)
(* in a file row; the next reopen replies ESTALE for the live object.      *)
(*                                                                         *)
(* Put in by BtimeBugs = {"refresh_raw"}, on MC_ident_btime_drop.cfg (row  *)
(* F332, case C4; docs/plan/notes/btime-design-2026-11-02.md section 5).   *)
(* Expected: Invariant ServedWhileLive is violated.                        *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
