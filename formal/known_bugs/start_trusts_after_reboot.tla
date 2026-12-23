\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE start_trusts_after_reboot ---------------------
(***************************************************************************)
(* Not the code: a start after an orderly stop trusts the dirty rows it   *)
(* carries though the machine rebooted since (StartTrusts without         *)
(* ~fm.reboot): a power loss after the stop may have dropped what the     *)
(* rows stand for, and the start reads nothing that would show it.        *)
(*                                                                         *)
(* Put in by StartTrusts <- StartTrustsAcrossBoots. Expected:             *)
(* CacheNeverWrong is violated: a create, an orderly stop recorded clean, *)
(* a power loss that drops the create, and a start that trusts D's row    *)
(* and serves the name.                                                   *)
(***************************************************************************)
EXTENDS MC

StartTrustsAcrossBoots ==
    dbCur.clean /\ ~fm.newinst /\ ~DeadConnectionMayLive
=============================================================================
