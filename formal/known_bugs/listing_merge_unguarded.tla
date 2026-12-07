\* SPDX-License-Identifier: MIT
---------------------- MODULE listing_merge_unguarded ----------------------
(***************************************************************************)
(* F818, the merge without its rule: a population records its listing      *)
(* without waiting, and every name as it read it (ListingMayRecord <-      *)
(* RecordsEveryName), whatever mutation of the name came in between.       *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated. A readdir reads D (a absent); a  *)
(* create of a runs phase 1 (a's row unknown) and its syscall; the         *)
(* listing records a absent and D complete while the create is still in    *)
(* flight, so the cache says a is absent and the backing filesystem has    *)
(* it (TLC: 244 distinct states, depth 6).                                 *)
(***************************************************************************)
EXTENDS MC
=============================================================================
