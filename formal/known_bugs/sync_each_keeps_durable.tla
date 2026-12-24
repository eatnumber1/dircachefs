\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE sync_each_keeps_durable -----------------------
(***************************************************************************)
(* Not the code (row F3061): a point of one object clears its row and      *)
(* leaves the object in Context::dirty.durable, as it rightly leaves every *)
(* other one. Put in by StaysDurable <- NeverLeaves. Expected: CrashSafe   *)
(* is violated: a create in D, D's fsync and its row cleared, another      *)
(* create, whose phase 1 takes the fast path at normal durability: a power *)
(* loss may keep the create and lose the phase 1.                          *)
(***************************************************************************)
EXTENDS MC

NeverLeaves(r, cleared) == TRUE
=============================================================================
