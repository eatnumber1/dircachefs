\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE ident_unknown_as_zero ------------------------
(***************************************************************************)
(* An unknown birth time is stored as 0 (the epoch; ZeroBt, no object's),  *)
(* which reads back as a known epoch; the next reopen replies ESTALE for   *)
(* the live object.                                                        *)
(*                                                                         *)
(* Put in by BtimeBugs = {"unknown_as_zero"}, ZeroBt = 6, on               *)
(* MC_ident_btime_drop.cfg (row F332, case C6a, C6b;                       *)
(* docs/plan/notes/btime-design-2026-11-02.md section 5). Expected:        *)
(* Invariant ServedWhileLive is violated.                                  *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
