\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE rename_recover_keeps_e_names -------------------
(***************************************************************************)
(* Not the code (P6-S7, a premise for RecoveryForgetsDirty's clause for    *)
(* E's names): recovery forgets a dirty E's attributes and keeps its rows  *)
(* (RecoverE <- RecoverKeepsENames). rename_recover_keeps_e keeps both, so *)
(* with either half of the clause dropped the other still fails there.     *)
(* Expected: RecoveryForgetsDirty is violated once a rename across D and E *)
(* links a row in E: a dirty E's row survives recovery.                    *)
(***************************************************************************)
EXTENDS MC
RecoverKeepsENames(d) ==
    IF d.edirty
    THEN [d EXCEPT !.eattrValid = FALSE, !.eattr = 0, !.edirty = FALSE]
    ELSE d
=============================================================================
