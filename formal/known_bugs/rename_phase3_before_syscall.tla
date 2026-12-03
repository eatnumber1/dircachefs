\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE rename_phase3_before_syscall -------------------
(***************************************************************************)
(* Not historical (P6 S1, docs/plan/notes/                                 *)
(* p6-rename-tests-design-2026-10-31.md, section 3.3): a rename writes     *)
(* phase 3's outcome at phase 1 (the destination names the source, the     *)
(* source is absent, or the two swapped for RENAME_EXCHANGE), before its   *)
(* renameat2, and nothing undoes it when the syscall fails. Put in by      *)
(* overriding RenameMarks with Phase3AtPhase1 from the configuration.      *)
(*                                                                         *)
(* Expected: RenameErrorAtomic is violated: the renameat2 fails (EEXIST    *)
(* for RENAME_NOREPLACE over an existing name, or the abstract EREFUSED),  *)
(* the backing keeps both names, and the cache serves the rename that did  *)
(* not happen.                                                             *)
(***************************************************************************)
EXTENDS MC

Phase3AtPhase1(r, d) ==
    [MarkUnknown(d, {}, TRUE)
        EXCEPT !.dent[r.m] = r.src,
               !.dent[r.n] = IF r.fl = "exchange" THEN r.res.o ELSE Absent]
=============================================================================
