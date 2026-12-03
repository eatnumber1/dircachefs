\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE ident_btime_unmasked_match ---------------------
(***************************************************************************)
(* UpsertInode copies the statx birth-time field while STATX_BTIME is      *)
(* clear (a dummy): FindMatchingRows then calls the live object's row      *)
(* another object's.                                                       *)
(*                                                                         *)
(* Put in by BtimeBugs = {"upsert_raw"}, on MC_ident_btime_drop.cfg (row   *)
(* F332, case C1a; docs/plan/notes/btime-design-2026-11-02.md section 5).  *)
(* Expected: Invariant LiveRowMatches is violated.                         *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
