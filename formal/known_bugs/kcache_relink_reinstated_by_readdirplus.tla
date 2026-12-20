\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------- MODULE kcache_relink_reinstated_by_readdirplus ---------------
(***************************************************************************)
(* kcache_relink_reinstated_current's code on main, by another road: after *)
(* a relink whose record failed, a READDIRPLUS populates D                  *)
(* (PopulateDirectory, UpsertInode's holder, ReinstateInode) while the     *)
(* kernel's dentry of the name is still valid: the row back current with  *)
(* no written_ entry, and the entry's attributes installed (with the full  *)
(* timeout in the model, ReinstatedZero; always zero in the code, whose   *)
(* reply comes while the removed record still holds: the model is the     *)
(* looser).                                                                *)
(*                                                                         *)
(* Put in by ReinstateWritten <- written[o], ReinstateKeepsUnknown <-      *)
(* FALSE and ReinstateRoads <- {"readdirplus"}. Expected:                  *)
(* DcfsRecordsCurrent is violated, with no mapping at all.                 *)
(***************************************************************************)
EXTENDS kcache

WrittenAsItWas(o) == written[o]
RecordsCurrent(o, wr) == FALSE
ReaddirplusRoad == {"readdirplus"}
=============================================================================
