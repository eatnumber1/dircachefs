\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE ident_subvol_shared_nodeid ---------------------
(***************************************************************************)
(* Every subvolume served at one nodeid (the design row F1346 rejected),   *)
(* instead of 2^63 + its tree id: the kernel finds an inode by nodeid      *)
(* alone (fs/fuse/inode.c:fuse_inode_eq, Linux v6.18), so the second       *)
(* subvolume's reply reaches the first one's inode with another            *)
(* generation, and fuse_iget marks it bad                                  *)
(* (fs/fuse/fuse_i.h:fuse_stale_inode): its users get EIO.                 *)
(*                                                                         *)
(* Put in by "shared_nodeid" in SubvolBugs. Expected: NoBadInode is        *)
(* violated: look a up (s1, generation 4); look b up (s4, generation 6)    *)
(* while the kernel holds s1's inode.                                      *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
