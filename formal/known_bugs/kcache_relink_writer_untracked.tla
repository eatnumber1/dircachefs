\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE kcache_relink_writer_untracked -------------------
(***************************************************************************)
(* The code on main (4981bd45c and later). RecordRelinked inserts the     *)
(* relinked row with its attributes current (kSqlReinstateInode's         *)
(* attrs_valid = 1), whatever is open; and the object is in no written_   *)
(* entry: RetiredInMemory took the O_TMPFILE file's at its unnamed close,  *)
(* BeginWriting of the removed object puts it in open_for_write_ only, and *)
(* LinkRemoved adds none.                                                  *)
(*                                                                         *)
(* Put in by RelinkWritten <- written[o] and RelinkKeepsUnknown <- the     *)
(* rule for a LINK of an object                                            *)
(* that still has its row (DirCacheFS::Link's WriteAttrs) only; no mapping *)
(* at all (Gaps = {}), so the defect is shown without one. Expected:       *)
(* DcfsRecordsCurrent is violated: an O_TMPFILE file closed unnamed while  *)
(* an O_PATH descriptor holds it, opened for writing through               *)
(* /proc/self/fd, linked (its fields recorded current with the writer      *)
(* open), and written through passthrough: dcfs's record is behind the    *)
(* backing, and a GETATTR serves it (FreshAttr returns a valid row).       *)
(***************************************************************************)
EXTENDS kcache

WrittenEntryOnly(o) == written[o]
UnknownUnlessRemoved(o, wr) == ~Removed(o) /\ RelinkKeepsUnknownCode(o, wr)
=============================================================================
