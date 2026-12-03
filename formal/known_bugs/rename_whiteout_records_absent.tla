\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE rename_whiteout_records_absent --------------------
(***************************************************************************)
(* Not historical (followups row F321): a RENAME_WHITEOUT's phase 3        *)
(* records the source's name absent, as for a plain move, though the       *)
(* backing filesystem left a whiteout object there. Put in by overriding   *)
(* WhiteoutEntry with AbsentWhiteout (which answers Absent) from the       *)
(* configuration.                                                          *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: the cache answers "missing" for  *)
(* a name the backing filesystem holds (the whiteout).                     *)
(***************************************************************************)
EXTENDS MC

AbsentWhiteout(cur) == Absent
=============================================================================
