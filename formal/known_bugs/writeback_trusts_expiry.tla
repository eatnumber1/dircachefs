\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE writeback_trusts_expiry -----------------------
(***************************************************************************)
(* Not the plan: a row goes because the kernel's expiry has passed, with   *)
(* no call that makes its object durable.                                  *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: any change, and a point       *)
(* before the kernel has written it: no wait of dcfs's says it has. (Put   *)
(* in by CallsFor <- WaitsOnly and Covered <- AllRows.)                    *)
(***************************************************************************)
EXTENDS writeback

WaitsOnly(c) == {{"wait"}}
AllRows == db.rows
=============================================================================
