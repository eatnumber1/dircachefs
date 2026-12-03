\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE rename_keeps_src_known ----------------------
(***************************************************************************)
(* Not historical (P6 S1, docs/plan/notes/                                 *)
(* p6-rename-tests-design-2026-10-31.md, section 3.3): a rename's phase 1  *)
(* marks only the destination unknown and leaves the source's entry as     *)
(* the resolve recorded it. Put in by overriding RenameMarks with          *)
(* KeepSrcKnown from the configuration.                                    *)
(*                                                                         *)
(* Expected: RenameObservedAtomic is violated: at the renameat2 of "a" to  *)
(* "b", the backing moves "a", but the cache still answers "a" with the    *)
(* object it resolved, so other requests see "a" in both places.           *)
(***************************************************************************)
EXTENDS MC

KeepSrcKnown(r, d) == MarkUnknown(d, {r.m}, TRUE)
=============================================================================
