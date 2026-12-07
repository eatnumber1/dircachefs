\* SPDX-License-Identifier: MIT
---------------------- MODULE listing_merge_unstamped ----------------------
(***************************************************************************)
(* F818, the merge without its stamp: a population skips the names a       *)
(* mutation was in flight on at its snapshot or is at its record, but not  *)
(* those a mutation began on, and ended, in between (ListingMayRecord <-   *)
(* IgnoresStamp: no `nseq`).                                               *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: a readdir reads D (a absent); a  *)
(* create of a runs from phase 1 to its End; the listing records a absent. *)
(***************************************************************************)
EXTENDS MC
=============================================================================
