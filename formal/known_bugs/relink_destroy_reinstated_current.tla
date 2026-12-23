\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE relink_destroy_reinstated_current ------------------
(***************************************************************************)
(* Not the code: DESTROY gives a removed object whose relink's record      *)
(* failed its row back (RecordNamedRemoved) with its attributes current,   *)
(* dirty for a mutation, and no held_inodes row, whatever holds it. (The   *)
(* code's ReinstateInode marks the attributes unknown and writes the       *)
(* hold's row: DestroyReinstatesCode.)                                     *)
(*                                                                         *)
(* Put in by DestroyReinstates <- that row. Expected: CacheNeverWrong      *)
(* (FileOK) is violated: F retired, opened again for writing, linked with  *)
(* its record failing, the stop (the row current; no held row, so the stop *)
(* is recorded clean though a writer is left to the dead mount), a write   *)
(* through the dead mount, its close, and a start that finds no dead       *)
(* connection, trusts the clean database and serves F's old attributes.    *)
(* While the dead connection lives the start recovers and nothing is       *)
(* wrong, so DeadConnUnknown alone does not see it.                        *)
(***************************************************************************)
EXTENDS MC

DestroyReinstatesCurrent ==
    Commit([RelinkRow(dbCur, FALSE) EXCEPT !.fValid = TRUE,
                                           !.fAttr = bCur.f], FALSE)
=============================================================================
