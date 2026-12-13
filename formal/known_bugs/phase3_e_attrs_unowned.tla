\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE phase3_e_attrs_unowned ----------------------
(***************************************************************************)
(* Not historical (row F1513): a rename's phase 3 that records E's         *)
(* attributes, as its statx read them, without asking whether it still    *)
(* Owns E. Put in by overriding RenameEAttrsOwned (the rename's use of     *)
(* EAttrsOwned) with EAttrsUnowned from the configuration.                 *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: a rename of a in D to c in E     *)
(* takes E's statx in its phase 3; a rename of E within its parent (under  *)
(* no lock that excludes the first) runs its phase 1 and its syscall,      *)
(* which changes E's ctime; the first rename then records the attributes   *)
(* it read, which are no longer E's.                                       *)
(***************************************************************************)
EXTENDS MC
=============================================================================
