\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE start_trusts_new_instance ---------------------
(***************************************************************************)
(* Not the code: a start after an orderly stop on the same boot trusts    *)
(* the dirty rows it carries whatever instance of the backing filesystem  *)
(* it now serves (StartTrusts without ~fm.newinst).                       *)
(*                                                                         *)
(* Put in by StartTrusts <- StartTrustsAnyInstance. Expected:             *)
(* CacheNeverWrong is violated: a create, the backing filesystem stopped  *)
(* (FS_IOC_SHUTDOWN without the default flag), the orderly stop recorded  *)
(* clean, the administrator's remount (the create lost), and a start that *)
(* trusts D's row and serves the name.                                     *)
(***************************************************************************)
EXTENDS MC

StartTrustsAnyInstance ==
    dbCur.clean /\ ~fm.reboot /\ ~DeadConnectionMayLive
=============================================================================
