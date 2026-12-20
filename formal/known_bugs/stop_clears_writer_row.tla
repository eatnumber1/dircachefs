\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE stop_clears_writer_row -----------------------
(***************************************************************************)
(* Not the code: the stop's clear drops F's mutation's row though a        *)
(* writer's hold outlives the stop (StopKeepsF), so the stop is clean.     *)
(*                                                                         *)
(* Put in by StopKeepsF <- StopKeepsFNever. Expected: ClearedMeansSynced *)
(* is violated: a writable open of F, the stop clears F's mutation's row  *)
(* while the dead mount's write is not yet synced; a power loss may then  *)
(* leave F's row clean with the write lost or kept (and, further on, a    *)
(* capability recorded present stays served after the dead mount's write *)
(* removes it: CacheNeverWrong).                                          *)
(***************************************************************************)
EXTENDS MC

StopKeepsFNever(d) == FALSE
=============================================================================
