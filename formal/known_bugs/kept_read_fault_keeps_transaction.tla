\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE kept_read_fault_keeps_transaction ------------------
(***************************************************************************)
(* An error leaves the failed transaction open.                            *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: ReaderUsable is violated:   *)
(* the request got its error, and the reader goes back with a transaction  *)
(* in which each later read fails.                                         *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
