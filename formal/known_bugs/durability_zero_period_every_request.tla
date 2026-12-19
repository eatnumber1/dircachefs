\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE durability_zero_period_every_request ----------------
(***************************************************************************)
(* Known bug, not the code: vm.dirty_writeback_centisecs = 0 taken as a    *)
(* period of zero, so that every request runs a sync point. The kernel     *)
(* reads 0 as its periodic writeback turned off                            *)
(* (fs/fs-writeback.c:wb_check_old_data_flush, :2385, and wb_workfn's      *)
(* requeue, :2528, Linux v7.3-rc7), and dcfs follows it: no periodic sync  *)
(* point (russ, 2026-12-18, "No periodic sync").                           *)
(*                                                                         *)
(* Re-introduced by BugZeroPeriodEveryRequest. Expected:                   *)
(* NoPeriodicPointAtZero is violated: a request, whose start runs a sync   *)
(* point with no row due.                                                  *)
(***************************************************************************)
EXTENDS durability
=============================================================================
