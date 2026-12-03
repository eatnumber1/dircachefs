\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE idle_journal_abort ---------------------------
(***************************************************************************)
(* A limitation: a backing ext4 whose journal aborted while idle, so       *)
(* that its syncfs succeeds and makes nothing durable. The sync point      *)
(* models a syncfs with no journal handle since the abort                  *)
(* (SyncBarrier <- AbortedSyncfs), then clears the dirty set.              *)
(*                                                                         *)
(* Expected: CrashSafe is violated (create f, a sync point, a power loss   *)
(* that keeps the database and loses the create). The reading behind the   *)
(* model, and what a guest run must settle, are in                         *)
(* docs/plan/efforts/durability/d3-audit.md; the mechanism is in           *)
(* formal/README.md, "The backing filesystem's crash consistency", the     *)
(* row limitations/idle_journal_abort.                                     *)
(***************************************************************************)
EXTENDS MC

\* A syncfs that succeeds and persists nothing: the states since the last
\* durable point stay as they are.
AbortedSyncfs(r) == bSeq
=============================================================================
