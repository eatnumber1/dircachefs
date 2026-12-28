\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE kcache_relink_reinstated_by_resolve -----------------
(***************************************************************************)
(* kcache_relink_reinstated_current's code on main, by another road: after *)
(* a relink whose record failed, an unlink's or rename's own resolve of     *)
(* the name (RemoveChild, Rename: LookupOrPopulate misses the name phase 1 *)
(* of the failed link left unknown, and ResolveName or PopulateDirectory   *)
(* reaches UpsertInode's holder, ReinstateInode) gives the row back        *)
(* current with no written_ entry, the kernel's dentry of the name still   *)
(* valid.                                                                  *)
(*                                                                         *)
(* Put in by ReinstateWritten <- written[o], ReinstateKeepsUnknown <-      *)
(* FALSE and ReinstateRoads <- {"resolve"}. Expected: DcfsRecordsCurrent  *)
(* is violated, with no mapping at all.                                    *)
(***************************************************************************)
EXTENDS kcache

WrittenAsItWas(o) == written[o]
RecordsCurrent(o, wr) == FALSE
ResolveRoad == {"resolve"}
=============================================================================
