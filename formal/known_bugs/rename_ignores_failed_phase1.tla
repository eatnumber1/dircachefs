\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE rename_ignores_failed_phase1 --------------------
(***************************************************************************)
(* Not historical (row F330). The cache database's disk is full, so a      *)
(* rename's phase 1 records nothing, and the rename is made all the same   *)
(* instead of replying ENOSPC (Phase1Failure <- Phase1FailureIgnored).     *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: at the renameat2 of "a" to "b"   *)
(* the backing filesystem moves "a", and the cache still knows both names  *)
(* as they were.                                                           *)
(***************************************************************************)
EXTENDS MC
=============================================================================
