\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE writeback_fresh_trusted -----------------------
(***************************************************************************)
(* Not the plan: dcfs until row F3151. A start on another boot believes a  *)
(* cache that was made on the last one.                                    *)
(*                                                                         *)
(* Expected: CrashSafe is violated: the commit of a change of D fails with *)
(* nothing running, the cache is deleted, the sync that the new one owes   *)
(* returns 0 at a second start, D is recorded as the kernel shows it, and  *)
(* the power goes. (Put in by DoubtsFresh <- Off.)                         *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
