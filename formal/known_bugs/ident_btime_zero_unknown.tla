\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE ident_btime_zero_unknown ----------------------
(***************************************************************************)
(* A known birth time of 0 (the epoch; ZeroBt is o1's) is taken as         *)
(* unknown, so where the birth time is the only evidence it tells o1 from  *)
(* nothing: o1 unlinked and o3 created on inode number 1 behind dcfs's     *)
(* back, o1's row matches o3.                                              *)
(*                                                                         *)
(* Put in by BtimeBugs = {"zero_unknown"}, ZeroBt = 1, on                  *)
(* MC_ident_btime.cfg (row F332, case C3;                                  *)
(* docs/plan/notes/btime-design-2026-11-02.md section 5). Expected:        *)
(* Invariant ReuseDetected is violated.                                    *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
