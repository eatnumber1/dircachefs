\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE stop_clears_writer_row -----------------------
(***************************************************************************)
(* Not the code: the stop records clean though a writer's hold outlives   *)
(* it (StopKeepsF), so the next start may trust F's mutation's row.       *)
(*                                                                         *)
(* Put in by StopKeepsF <- StopKeepsFNever. Expected: CacheNeverWrong     *)
(* (CapOK) is violated: F is opened for writing and a getxattr records its *)
(* security.capability; the stop, recorded clean; a write through the dead *)
(* mount removes the capability on the backing alone, and the writer       *)
(* closes; the start finds no dead connection, trusts F's row (its late    *)
(* close only ends the hold) and serves the capability.                    *)
(***************************************************************************)
EXTENDS MC

StopKeepsFNever(d) == FALSE
=============================================================================
