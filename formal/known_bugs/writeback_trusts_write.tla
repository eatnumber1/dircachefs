\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE writeback_trusts_write ------------------------
(***************************************************************************)
(* Not the plan: a row goes once the kernel has written its object (as     *)
(* /proc would say of its pages), though the filesystem has not committed  *)
(* it.                                                                     *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a change, the kernel's write, *)
(* and a point before the commit. (Put in by CallsFor <- WaitsOnly and     *)
(* Covered <- WrittenRows.)                                                *)
(***************************************************************************)
EXTENDS writeback

WaitsOnly(c) == {{"wait"}}
WrittenRows ==
    {r \in db.rows : \A i \in Behind(r) : st[i] \in {"clean", "trans"}}
=============================================================================
