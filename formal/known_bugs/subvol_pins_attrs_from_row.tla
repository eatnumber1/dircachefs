\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE subvol_pins_attrs_from_row ---------------------
(***************************************************************************)
(* Known bug: the code before the clone-of-SOURCE plan's slice S5d. A      *)
(* stub's entry and attribute replies carried its root's attributes from  *)
(* its `subvolumes` row, as the probe of its name read them               *)
(* (DirCacheFS::StubEntry answered from cache::GetSubvolume), with the    *)
(* normal attribute timeout; writes inside the subvolume never pass       *)
(* through dcfs, so its mtime, ctime and size were never read again.      *)
(*                                                                         *)
(* Put back by BugAttrsFromRow. Expected: AttrsLive is violated: the      *)
(* probe of name 1 records v1's attributes; a write inside v1; a LOOKUP   *)
(* of name 1 replies the recorded ones.                                    *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
