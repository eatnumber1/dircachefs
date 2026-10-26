\* SPDX-License-Identifier: MIT
----------------------- MODULE gate_pending_not_sent ------------------------
(***************************************************************************)
(* Known bug, not the code: the signals queued while the client starts are *)
(* never sent to it (BugPendingNotSent), the loop over `pending` gone.     *)
(* Expected: QueuedSignalsSent is violated.                                *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
