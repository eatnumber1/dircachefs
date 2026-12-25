\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE fill_ends_unprobed_absent --------------------
(***************************************************************************)
(* A population that ends early and forgets the names it did not probe: it *)
(* marks the directory complete with no row for them, which says that they *)
(* are absent. Put in by overriding UnprobedRow with dcfs_base.tla's       *)
(* NoRowOfTheUnprobed from the configuration.                              *)
(*                                                                         *)
(* Expected: CompleteNeverHides is violated: a and b exist; a lookup lists *)
(* the directory, ends after a, and b is there with the listing complete   *)
(* and no row.                                                             *)
(***************************************************************************)
EXTENDS MC
=============================================================================
