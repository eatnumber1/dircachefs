\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE ident_btime_unmasked_verify ---------------------
(***************************************************************************)
(* UpsertInode copies the statx birth-time field while STATX_BTIME is      *)
(* clear (a dummy): VerifyBackingIdentity then replies ESTALE for the live *)
(* object.                                                                 *)
(*                                                                         *)
(* Put in by BtimeBugs = {"upsert_raw"}, on MC_ident_btime_drop.cfg (row   *)
(* F332, case C1b; docs/plan/notes/btime-design-2026-11-02.md section 5).  *)
(* Expected: Invariant ServedWhileLive is violated.                        *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
