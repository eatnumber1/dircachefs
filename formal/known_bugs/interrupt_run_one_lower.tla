\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE interrupt_run_one_lower ----------------------
(***************************************************************************)
(* Not a bug of dcfs: dcfs.tla's Run one lower than a create or an unlink  *)
(* needs, as if the request did one backing syscall too many. It shows     *)
(* that InterruptBound catches a mutation that does, also where interrupts *)
(* arrive only where they matter (CanArriveWhereItMatters).                *)
(*                                                                         *)
(* Put in by overriding Run from the configuration. Expected:              *)
(* InterruptBound is violated.                                             *)
(* - A create, interrupted before its syscall, takes that, the probe of    *)
(*   its new name and the refresh of D's attributes: 3.                    *)
(* - An unlink, interrupted before its population's read, takes that, the  *)
(*   probe of its name, its syscall and the refresh of D's attributes: 4.  *)
(***************************************************************************)
EXTENDS MC

\* (Written out: an override cannot refer to what it overrides. The
\* configurations have requests of the one kind alone.)
RunOneLowerForCreate(kind) == 2
RunOneLowerForUnlink(kind) == 3
=============================================================================
