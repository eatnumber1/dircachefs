\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE phase3_f_attrs_unowned ----------------------
(***************************************************************************)
(* Not historical (row F1513): a setattr of F whose phase 3 records F's    *)
(* attributes, as its statx read them, without asking whether it still     *)
(* Owns F. Put in by overriding FAttrsOwned with FAttrsUnowned.            *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: one setattr of F takes F's       *)
(* statx in its phase 3; a second setattr runs its phase 1 and its         *)
(* syscall; the first records the attributes it read, behind what F has    *)
(* now (FileOK: never behind but for the access time); the second, no      *)
(* longer owning F, records nothing.                                       *)
(***************************************************************************)
EXTENDS MC
FAttrsUnowned(r) == TRUE
=============================================================================
