\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE late_close_before_gone -----------------------
(***************************************************************************)
(* Not the code: the run ends its distrust of F (DeadGone) while the dead *)
(* connection still lives, as a start that trusted a scan for holders did *)
(* when the scan missed one.                                               *)
(*                                                                         *)
(* Put in by DeadGoneWhen <- DeadGoneAnyTime. Expected: DeadConnUnknown is *)
(* violated: F opened, the daemon dies with the open still held, the start *)
(* keeps F unknown, the run stops distrusting at once, and a getattr       *)
(* records F's attributes current while the dead mount may still read or   *)
(* write F.                                                                *)
(***************************************************************************)
EXTENDS MC

DeadGoneAnyTime == TRUE
=============================================================================
