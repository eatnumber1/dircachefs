\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE recovery_keeps_listed ----------------------
(***************************************************************************)
(* A start after a crash forgets what the names of a dirty directory lead  *)
(* to, but keeps a name that is only listed. Put in by overriding          *)
(* UnknownIfRow with dcfs_steps.tla's UnknownUnlessListed from the         *)
(* configuration.                                                          *)
(*                                                                         *)
(* Expected: CrashSafe is violated: a readdir lists the directory after a  *)
(* create, whose name is listed; the crash undoes the create, and the      *)
(* recovery keeps the name.                                                *)
(***************************************************************************)
EXTENDS MC
=============================================================================
