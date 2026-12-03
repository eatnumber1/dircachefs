\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE sync_mark_no_allowance -----------------------
(***************************************************************************)
(* Not the code, and not historical (step 25.28f): CleanNotBehind without  *)
(* its exception (AtimeMarkDropped <- NoMarkAllowance), under ext4, arm A, *)
(* "aged" and the kernel's writeback clock. A mark made by a normal commit *)
(* (an open of F that marks its row atime-dirty, OpenMark) is lost to a    *)
(* power loss until the cache's next durable point; a read through the     *)
(* open stamps F's access time on the backing meanwhile, and the inode's   *)
(* writeback, or any step that persists F's attributes, makes it durable.  *)
(* The clean row the database keeps is then behind the backing. dcfs       *)
(* accepts that loss (an access time only: README.md, fm.lost), and the    *)
(* property must name it.                                                  *)
(*                                                                         *)
(* Expected: CleanNotBehind is violated: F's getattr records F's           *)
(* attributes (clean), a cold open marks the row atime-dirty at normal     *)
(* durability, a read through it stamps the access time on the backing; a  *)
(* power loss may keep the stamp (BCrash) and the database state before    *)
(* the mark, clean and behind. The fixed model holds in these bounds:      *)
(* MC_sync_ext4_a_aged_atime has them (and more).                          *)
(***************************************************************************)
EXTENDS MC

NoMarkAllowance(s, t) == FALSE
=============================================================================
