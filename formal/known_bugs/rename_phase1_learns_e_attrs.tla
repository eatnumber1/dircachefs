\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE rename_phase1_learns_e_attrs -------------------
(***************************************************************************)
(* Not the code (P6-S7, a premise for CacheLearnsAtCommit's clause for E): *)
(* phase 1 of a rename across D and E marks E dirty and records E's        *)
(* attributes as the backing has them now, instead of making them unknown  *)
(* (MarkUnknownE <- MarkLearnsE). Expected: CacheLearnsAtCommit is         *)
(* violated at that phase 1, a step that commits nothing it read.          *)
(***************************************************************************)
EXTENDS MC
MarkLearnsE(d, names) ==
    IF names \cap ENames # {}
    THEN [d EXCEPT !.eattrValid = TRUE, !.eattr = bCur.ever, !.edirty = TRUE]
    ELSE d
=============================================================================
