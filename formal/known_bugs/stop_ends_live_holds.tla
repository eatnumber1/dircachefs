\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE stop_ends_live_holds ------------------------
(***************************************************************************)
(* Not the code: the stop ends F's written hold without asking whether an *)
(* open file or a mapping of F is left (row F3038).                        *)
(*                                                                         *)
(* Put in by NoOpenFileLeft <- NotAsked. Expected: CacheNeverWrong is      *)
(* violated: F opened for writing and mapped, the open released, a stop    *)
(* that records F's attributes current and is clean, a store through the   *)
(* mapping, its munmap, and a start that finds no dead connection, trusts  *)
(* the row and serves the attributes from before the store.                *)
(***************************************************************************)
EXTENDS MC

NotAsked == TRUE
=============================================================================
