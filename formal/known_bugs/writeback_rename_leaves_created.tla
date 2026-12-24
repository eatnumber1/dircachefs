\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE writeback_rename_leaves_created -------------------
(***************************************************************************)
(* Not the plan: a rename or a link of a new object leaves its row as its  *)
(* create made it, for its directory's fsync to clear.                     *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a create in D, a rename to E, *)
(* and E's fsync, which makes the name durable and F no newer than its     *)
(* create, its ctime since in memory. (Put in by NeedOf <-                 *)
(* RenameNeedsNothing.)                                                    *)
(***************************************************************************)
EXTENDS writeback

RenameNeedsNothing(k) ==
    CASE k = "open" \/ UnseenMark -> "written"
      [] k \in {"create", "move", "link"} -> "created" [] OTHER -> "changed"
=============================================================================
