\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE unlink_reply_eagain ------------------------
(***************************************************************************)
(* The model before P6 S1 (docs/plan/notes/                                *)
(* p6-rename-tests-design-2026-10-31.md, section 3.2, Main's ruling Q3):   *)
(* without the kernel's lock, an unlink whose phase 1 does not verify      *)
(* replies EAGAIN instead of waiting and resolving again, as a rename did. *)
(* Put in by overriding Phase1Refusal with dcfs.tla's ReplyEagain from the *)
(* configuration.                                                          *)
(*                                                                         *)
(* Expected: UnlinkNeverRefused is violated: a create or another unlink    *)
(* changes D's entries while the unlink resolves its name, and the         *)
(* unlink's phase 1 replies EAGAIN.                                        *)
(***************************************************************************)
EXTENDS MC
=============================================================================
