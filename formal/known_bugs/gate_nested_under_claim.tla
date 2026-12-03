\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE gate_nested_under_claim -----------------------
(***************************************************************************)
(* Known bug, not the code (the code refuses, RefuseUnderClaim): a gate    *)
(* started by a client that holds a claim (BugHoldThroughProgram: the      *)
(* client is the program, and keeps its units) while another claim is at   *)
(* the head of the line. A claim that does not fit keeps admission while   *)
(* it waits, so the nested gate cannot even begin. Two units: gate 1 (a    *)
(* run of weight 1) holds one; gate 3 (weight 2) is admitted, takes the    *)
(* other, and blocks on gate 1's unit with admission held; gate 2, started *)
(* by gate 1's client, waits for admission, and gate 1's client waits for  *)
(* gate 2. A unit is free the whole time. Expected: a deadlock.            *)
(* MC_gate_nested_refused.cfg is the same cell with the refusal.           *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
