\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE rename_reply_eagain ------------------------
(***************************************************************************)
(* The model before P6 S1 (docs/plan/notes/                                *)
(* p6-rename-tests-design-2026-10-31.md, section 3.2): without the         *)
(* kernel's lock, a rename whose phase 1 does not verify (a change of D's  *)
(* entries overlapped its resolve) replies EAGAIN instead of waiting and   *)
(* resolving again. docs/design.md forbids it: "waiting or ... retrying    *)
(* without bound". Put in by overriding Phase1Refusal with dcfs.tla's      *)
(* ReplyEagain from the configuration.                                     *)
(*                                                                         *)
(* Expected: RenameNeverRefused is violated: two renames of "a" and "b"    *)
(* overlap, and the second one's phase 1 replies EAGAIN.                   *)
(***************************************************************************)
EXTENDS MC
=============================================================================
