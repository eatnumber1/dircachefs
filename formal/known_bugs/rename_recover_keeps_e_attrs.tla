\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE rename_recover_keeps_e_attrs -------------------
(***************************************************************************)
(* Not the code (P6-S7, a premise for RecoveryForgetsDirty's clause for    *)
(* E's attributes): recovery makes a dirty E's names unknown and keeps its *)
(* attributes (RecoverE <- RecoverKeepsEAttrs). Expected:                  *)
(* RecoveryForgetsDirty is violated once a rename across D and E has       *)
(* refreshed E's attributes while E is dirty: they survive recovery.       *)
(***************************************************************************)
EXTENDS MC
RecoverKeepsEAttrs(d) ==
    IF d.edirty
    THEN [d EXCEPT !.dent = [x \in Names |-> IF x \in ENames
                                            THEN UnknownIfRow(d.dent[x])
                                            ELSE d.dent[x]],
                   !.edirty = FALSE]
    ELSE d
=============================================================================
