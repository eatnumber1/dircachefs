\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE gate_cancel_while_launching ---------------------
(***************************************************************************)
(* Known bug: not the code. A signal while the client starts raises        *)
(* AdmissionCancelled, as it does before the client exists, instead of     *)
(* waiting in `pending` (BugCancelWhileLaunching). Between Popen's return  *)
(* and the binding of `child` the exception leaves reserve's body, and its *)
(* claim goes while the client runs. Expected: ClientRunsUnderClaim is     *)
(* violated.                                                               *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
