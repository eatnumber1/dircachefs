\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE writeback_name_not_durable ----------------------
(***************************************************************************)
(* Not the plan: a file's own fsync clears its row though the directory    *)
(* that got its name is dirty.                                             *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a create in D, and F's fsync: *)
(* a power loss may leave F with no name. (Put in by NameDurable <-        *)
(* NoNameAsked.)                                                           *)
(***************************************************************************)
EXTENDS writeback

NoNameAsked == TRUE
=============================================================================
