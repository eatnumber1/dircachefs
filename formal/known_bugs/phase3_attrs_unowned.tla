\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE phase3_attrs_unowned -----------------------
(***************************************************************************)
(* Not historical (row F1513, phase 3 as one transaction): a mutation's    *)
(* phase 3 that records D's attributes, as its statx read them, without    *)
(* asking whether it still Owns D. Put in by overriding DirAttrsOwned with *)
(* DirAttrsUnowned from the configuration.                                 *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: a create of a name in D reads    *)
(* D's attributes after its syscall; a rename of D in its parent           *)
(* ("drename", not under D's lock) runs its phase 1 and its syscall,       *)
(* which change D's attributes; the create's phase 3 then records the      *)
(* attributes it read as valid, which are no longer D's.                    *)
(***************************************************************************)
EXTENDS MC
=============================================================================
