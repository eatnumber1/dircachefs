\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE gate_drop_signal_while_launching ------------------
(***************************************************************************)
(* Known bug: not the code. A signal while the client starts is dropped    *)
(* instead of waiting in `pending` (BugDropSignalWhileLaunching): the      *)
(* client never gets the SIGINT its gate was sent. Expected:               *)
(* NoSignalLostWhileClientRuns is violated.                                *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
