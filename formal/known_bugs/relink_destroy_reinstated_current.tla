\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE relink_destroy_reinstated_current ------------------
(***************************************************************************)
(* The code on main: DESTROY gives a removed object whose relink's record  *)
(* failed its row back (RecordNamedRemoved) with its attributes current    *)
(* (kSqlReinstateInode's attrs_valid = 1), dirty for a mutation, and no    *)
(* held_inodes row, whatever holds it.                                     *)
(*                                                                         *)
(* Put in by DestroyReinstates <- that row. Expected: DeadConnUnknown is   *)
(* violated: F retired, opened again for reading, linked with its record   *)
(* failing, the stop (the row current, the reader left to the dead mount;  *)
(* the stop's sync point clears the mutation's row, which no held mark     *)
(* keeps), the next start serves F's row as current while the dead mount  *)
(* may still read it.                                                      *)
(***************************************************************************)
EXTENDS MC

DestroyReinstatesCurrent ==
    Commit([RelinkRow(dbCur, FALSE) EXCEPT !.fValid = TRUE,
                                           !.fAttr = bCur.f], FALSE)
=============================================================================
