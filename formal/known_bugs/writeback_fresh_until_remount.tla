\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE writeback_fresh_until_remount --------------------
(***************************************************************************)
(* Not the plan: the first start that doubts a fresh cache takes its mark  *)
(* away, also a start over another mount of SOURCE in the same boot, which *)
(* may show the same superblock and its page cache.                        *)
(*                                                                         *)
(* Expected: CrashSafe is violated: F's data is not written, the cache is  *)
(* deleted, SOURCE is mounted again, the start forgets and takes the mark  *)
(* away, F is recorded again with the size that the disk has not, and the  *)
(* power goes. (Put in by RemountedFresh <- NoLonger.)                     *)
(***************************************************************************)
EXTENDS writeback

NoLonger(fresh) == FALSE
=============================================================================
