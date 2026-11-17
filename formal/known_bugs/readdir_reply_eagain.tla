\* SPDX-License-Identifier: MIT
------------------------ MODULE readdir_reply_eagain ------------------------
(***************************************************************************)
(* The model before F818: a readdir or readdirplus whose listing is still  *)
(* not listable after its one population replies EAGAIN instead of waiting *)
(* and populating again (DirCacheFS::ListCached, TODO(coroutines)). Put in *)
(* by overriding ListingRefusal with dcfs_ns_reads.tla's ReplyEagain from  *)
(* the configuration.                                                      *)
(*                                                                         *)
(* Expected: ReaddirNeverRefused is violated: a create of a name in D is   *)
(* in flight when the readdir's one population commits, so the listing is  *)
(* not recorded, and the readdir replies EAGAIN.                           *)
(***************************************************************************)
EXTENDS MC
=============================================================================
