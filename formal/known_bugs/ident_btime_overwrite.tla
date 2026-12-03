\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE ident_btime_overwrite ------------------------
(***************************************************************************)
(* UpsertInode's match writes a probe's unknown birth time over the row's  *)
(* known one.                                                              *)
(*                                                                         *)
(* Put in by BtimeBugs = {"upsert_overwrite"}, on MC_ident_btime_drop.cfg  *)
(* (row F332, case C2a; docs/plan/notes/btime-design-2026-11-02.md section *)
(* 5). Expected: Action property KnownBtimeKept is violated.               *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
