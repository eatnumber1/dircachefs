\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE rename_reply_enospc_after_success ------------------
(***************************************************************************)
(* Not historical (row F330). The cache database's disk fills between a    *)
(* rename's phases, so its phase 3 records nothing, and the rename, which  *)
(* happened, replies ENOSPC (R3FailedReply <- R3FailedReplyFull).          *)
(*                                                                         *)
(* Expected: RenameErrorAtomic is violated: a rename whose renameat2       *)
(* succeeded replies an error.                                             *)
(***************************************************************************)
EXTENDS MC
=============================================================================
