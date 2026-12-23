\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE forget_marks_nothing ------------------------
(***************************************************************************)
(* Not the code: the kernel's last FORGET of a written F whose row a sync  *)
(* point cleared since its last writable release fills with no mark,       *)
(* whatever F reads (row F3014).                                           *)
(*                                                                         *)
(* Put in by ForgetMarks <- NoForgetMarks. Expected: ClearedMeansSynced is *)
(* violated: F opened for writing and mapped, its last writable release,   *)
(* a sync point clears its row, a store through the mapping (FMapStore,    *)
(* in memory only), munmap, and the FORGET's fill, with no mark, records   *)
(* F current on the clean row while the store is not on the disk: a power  *)
(* loss would keep that row and lose the store.                            *)
(***************************************************************************)
EXTENDS MC

NoForgetMarks == FALSE
=============================================================================
