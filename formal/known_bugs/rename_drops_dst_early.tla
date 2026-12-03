\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE rename_drops_dst_early ----------------------
(***************************************************************************)
(* Not historical (P6 S1, docs/plan/notes/                                 *)
(* p6-rename-tests-design-2026-10-31.md, section 3.3): a rename's phase 1  *)
(* records the destination absent instead of unknown, as if the source     *)
(* were already gone from under it. Put in by overriding RenameMarks with  *)
(* DropDstEarly from the configuration.                                    *)
(*                                                                         *)
(* Expected: RenameObservedAtomic is violated: a rename of "a" over an     *)
(* existing "b" makes "b" missing at its phase 1, a step that is no        *)
(* syscall, though "b" exists in the backing until the renameat2.          *)
(***************************************************************************)
EXTENDS MC

DropDstEarly(r, d) ==
    [MarkUnknown(d, {r.n}, TRUE) EXCEPT !.dent[r.m] = Absent]
=============================================================================
