\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE ident_trace_zero_unknown ----------------------
(***************************************************************************)
(* The trace recorder takes a known birth time of 0 (the epoch; ZeroBt is  *)
(* o1's) as unknown (IdentityResolved, Key): against o2, dcfs decides      *)
(* "other" and the recorder writes "unknown". The recorder's rule, stated  *)
(* as TracedKnown; its C++ is the red tests'.                              *)
(*                                                                         *)
(* Put in by BtimeBugs = {"trace_zero_unknown"}, ZeroBt = 1, on            *)
(* MC_ident_btime.cfg (row F332, case C8;                                  *)
(* docs/plan/notes/btime-design-2026-11-02.md section 5). Expected:        *)
(* Invariant RecordedOutcomeAgrees is violated.                            *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
