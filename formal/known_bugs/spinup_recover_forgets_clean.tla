\* SPDX-License-Identifier: MIT
-------------------- MODULE spinup_recover_forgets_clean --------------------
(***************************************************************************)
(* Not the code (step 25.28g): a recovery that forgets D's attributes      *)
(* though D's row is clean (cache::RecoverDirty forgetting every row).     *)
(*                                                                         *)
(* Put in by Recover <- RecoverForgetsClean, in MC_spinup_recovery.cfg's  *)
(* configuration. Expected: RecoverySpinBound is violated: a power loss   *)
(* with D's row clean and known (nothing owed); after the start a getattr *)
(* of D must statx it, on a cold kernel: a spin-up the bound does not     *)
(* allow.                                                                  *)
(***************************************************************************)
EXTENDS spinup

RecoverForgetsClean ==
    RecoverWith(LAMBDA d : [d EXCEPT !.attrValid = FALSE, !.attr = 0])
=============================================================================
