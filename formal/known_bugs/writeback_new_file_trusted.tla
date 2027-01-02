\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE writeback_new_file_trusted ----------------------
(***************************************************************************)
(* Not the plan: dcfs until row F3151. A cache that is made anew records a *)
(* file as the kernel shows it, and does not ask what the disk has.        *)
(*                                                                         *)
(* Expected: CrashSafe is violated: the write of F's data fails, the cache *)
(* is deleted, the sync that the new one owes returns 0 at a second start, *)
(* F is recorded with the size that the kernel shows, and the power goes.  *)
(* (Put in by AsksTheDisk <- Off.)                                         *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
