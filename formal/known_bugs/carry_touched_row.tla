\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE carry_touched_row --------------------------
(***************************************************************************)
(* Not the code: a mutation of an object whose dirty row the run carried  *)
(* from an orderly stop leaves the row marked as carried (an insert into  *)
(* `dirty` that finds the row and keeps its seq, which is what the code   *)
(* did before the row said anything at a start). A crash's start then     *)
(* trusts a row the crashed run changed the object of.                    *)
(*                                                                         *)
(* Put in by TouchRow <- TouchIgnored. Expected: CacheNeverWrong (CapOK)  *)
(* is violated: a writer of F opens and closes, an orderly stop, a start  *)
(* that carries F's row; F is opened for writing again and a getxattr     *)
(* records its security.capability; the daemon dies; a write through the  *)
(* dead mount removes the capability on the backing alone, and the writer *)
(* closes; the start carries F's row and serves the capability.           *)
(***************************************************************************)
EXTENDS MC

TouchIgnored(carried, o) == carried
=============================================================================
