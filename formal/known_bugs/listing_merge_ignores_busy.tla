\* SPDX-License-Identifier: MIT
-------------------- MODULE listing_merge_ignores_busy ---------------------
(***************************************************************************)
(* F818, the merge without its busy names: a population skips the names    *)
(* a mutation began on after its snapshot (`nseq`), but not those whose    *)
(* mutation was in flight at its snapshot or is at its record              *)
(* (ListingMayRecord <- IgnoresBusy: no `rdBusy`, no BusyNames).           *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: a create of a runs phase 1; a    *)
(* readdir takes its snapshot and reads D (a absent) before the create's   *)
(* syscall; the listing records a absent while the backing filesystem has  *)
(* it.                                                                     *)
(***************************************************************************)
EXTENDS MC
=============================================================================
