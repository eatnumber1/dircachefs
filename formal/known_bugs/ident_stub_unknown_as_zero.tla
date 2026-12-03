\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE ident_stub_unknown_as_zero ---------------------
(***************************************************************************)
(* SetRefused stores 0 (the epoch; ZeroBt, no object's) for an unknown     *)
(* birth time, since the columns are NOT NULL.                             *)
(*                                                                         *)
(* Put in by BtimeBugs = {"unknown_as_zero"}, ZeroBt = 6, on               *)
(* MC_ident_stubs_btime_drop.cfg (row F332, case C5b;                      *)
(* docs/plan/notes/btime-design-2026-11-02.md section 5). Expected:        *)
(* Invariant StubBtimeIsItsBoundarys is violated.                          *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
