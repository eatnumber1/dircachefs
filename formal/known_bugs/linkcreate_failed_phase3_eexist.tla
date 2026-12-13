\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE linkcreate_failed_phase3_eexist ------------------
(***************************************************************************)
(* Not the code (row F1513): the link of an unnamed file into D whose      *)
(* phase 3 fails replying EEXIST, as a create's does, where the code       *)
(* (DirCacheFS::Link) replies 0 with the file's entry. Put in by           *)
(* overriding CRecFailedReply with CRecFailedEexist.                       *)
(*                                                                         *)
(* Expected: ReplyObservable is violated: ReplyWitnessed allows EEXIST     *)
(* after a successful syscall for a create alone, the name existing; the  *)
(* linkcreate's syscall succeeded, so its reply must be its success.       *)
(***************************************************************************)
EXTENDS MC
=============================================================================
