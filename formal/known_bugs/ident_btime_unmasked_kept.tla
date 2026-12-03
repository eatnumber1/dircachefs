\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE ident_btime_unmasked_kept ----------------------
(***************************************************************************)
(* A listing's (or a lookup's) UpsertInode, through BindAttrs, writes a    *)
(* poisoned probe's dummy over the row's known birth time (the stored      *)
(* dummy; the listing's compare is ident_record_child_raw).                *)
(*                                                                         *)
(* Put in by BtimeBugs = {"upsert_raw"}, on MC_ident_btime_drop.cfg (row   *)
(* F332, case C1c; docs/plan/notes/btime-design-2026-11-02.md section 5).  *)
(* Expected: Action property KnownBtimeKept is violated.                   *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
