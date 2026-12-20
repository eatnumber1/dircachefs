\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE kcache_relink_reinstated_current ------------------
(***************************************************************************)
(* The code on main on the other road to a relinked row: the relink's      *)
(* record fails after the linkat (LinkRemoved keeps the removed record,    *)
(* removed_.NoteNamed), and the next resolve of the name gives the row     *)
(* back through UpsertInode's holder, ReinstateInode, with attrs_valid = 1 *)
(* (kSqlReinstateInode) and no written_ entry, whatever is open. The relink *)
(* itself follows the rule here.                                           *)
(*                                                                         *)
(* Put in by ReinstateWritten <- written[o] and ReinstateKeepsUnknown <-   *)
(* FALSE, with no mapping at all (Gaps = {}). Expected: DcfsRecordsCurrent *)
(* is violated: an O_TMPFILE file closed unnamed while an O_PATH           *)
(* descriptor holds it, opened for writing through /proc/self/fd, linked   *)
(* (the record fails, EEXIST), looked up (the row given back current, the *)
(* writer open), written through passthrough.                              *)
(***************************************************************************)
EXTENDS kcache

WrittenAsItWas(o) == written[o]
RecordsCurrent(o, wr) == FALSE
\* The road (ReinstateRoads): a LOOKUP of the name.
LookupRoad == {"lookup"}
=============================================================================
