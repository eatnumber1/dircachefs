\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE gate_full_starved ---------------------------
(***************************************************************************)
(* Known bug: the starvation of 2026-10-31, in the model. The gate as it   *)
(* was lets go of admission to wait (BugAdmitWhileWaiting); beside a       *)
(* stream of light invocations (gate_stream.tla, the same cell as          *)
(* MC_gate_stream.cfg) the full-budget gate scans, finds one unit, waits   *)
(* for the other, and the light that begins again takes it first, for      *)
(* ever. Expected: EveryGateEnds is violated.                              *)
(***************************************************************************)
EXTENDS gate_stream
=============================================================================
