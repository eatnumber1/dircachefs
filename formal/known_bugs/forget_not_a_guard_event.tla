\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE forget_not_a_guard_event ----------------------
(***************************************************************************)
(* Not the code: the kernel's last FORGET of a written F advances no fill  *)
(* guard (row F3014).                                                      *)
(*                                                                         *)
(* Put in by ForgetGuard <- NoForgetGuard. Expected: CrashSafe is          *)
(* violated: F written and mapped, released, a sync point's snapshot and   *)
(* syncfs, a store through the mapping, munmap, the FORGET's fill on F's   *)
(* still-dirty row, and the sync point's clear, which nothing told of the  *)
(* store, clears the row the store needed.                                 *)
(***************************************************************************)
EXTENDS MC

NoForgetGuard == FALSE
=============================================================================
