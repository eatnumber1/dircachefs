\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE ident_record_child_raw -----------------------
(***************************************************************************)
(* RecordChild compares the raw birth-time fields: a poisoned or unknown   *)
(* side reads as different from the row, where BtimesAgree says they       *)
(* agree, and ReconcileAttrs is skipped.                                   *)
(*                                                                         *)
(* Put in by BtimeBugs = {"record_child_raw"}, on MC_ident_btime_drop.cfg  *)
(* (row F332, case C1c; docs/plan/notes/btime-design-2026-11-02.md section *)
(* 5). Expected: Invariant CompareAgrees is violated.                      *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
