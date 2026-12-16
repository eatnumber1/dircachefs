\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE dead_write_limits --------------------------
(***************************************************************************)
(* What F1555's clean stop with a file still open for writing does not     *)
(* deliver, as a checked counterexample (README "Limitations",             *)
(* docs/design.md "Access times"):                                         *)
(*                                                                         *)
(*  - dead_write_power_loss: the kernel writes F through the dead mount    *)
(*    after the stop (DeadWrite), when F's row is no longer dirty; the     *)
(*    next run reads F's security.capability (absent: the write removed    *)
(*    it) and records it; a power loss before the backing filesystem       *)
(*    wrote the dead write back keeps that record and loses the removal.   *)
(*    CrashSafe is violated. Before F1555 the stop left F's row dirty, so  *)
(*    the next start kept it dirty until its first sync point: that        *)
(*    covered the dead writes before that point, not those after, which    *)
(*    the dead mount may go on making for as long as the file is open.     *)
(***************************************************************************)
EXTENDS MC
=============================================================================
