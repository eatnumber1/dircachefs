\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE ident_net_handle_alone_proves --------------------
(***************************************************************************)
(* Row F1628: the start takes a row whose handle opens as its object's     *)
(* (the inode number is the row's) for proof, without comparing the change *)
(* time. A generation is no proof: btrfs's is the number of the            *)
(* transaction that made the inode                                         *)
(* (fs/btrfs/inode.c:btrfs_create_new_inode, Linux v6.18), so two          *)
(* filesystems filled alike give their files equal handles.                *)
(*                                                                         *)
(* Put in by SubvolBugs' "handle_alone_proves", with                       *)
(* MC_ident_net_same_root.cfg's backing. Expected:                         *)
(* HandlesResolveToTheirObject is violated: look a up (o1, row 1), durable *)
(* and clean; the client takes its handle; dcfs crashes, the root not      *)
(* current; the backing is swapped (o4 at a, with o1's handle bytes); the  *)
(* start tries row 1, which opens o4, and serves the cache; the client's   *)
(* handle reaches o4.                                                      *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
