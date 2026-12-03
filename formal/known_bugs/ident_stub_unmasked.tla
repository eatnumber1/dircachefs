\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE ident_stub_unmasked -------------------------
(***************************************************************************)
(* SetRefused stores a poisoned statx's dummy in the boundary's stub.      *)
(*                                                                         *)
(* Put in by BtimeBugs = {"stub_raw"}, on MC_ident_stubs_btime_drop.cfg    *)
(* (row F332, case C5a; docs/plan/notes/btime-design-2026-11-02.md section *)
(* 5). Expected: Invariant StubBtimeIsItsBoundarys is violated.            *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
