\* SPDX-License-Identifier: MIT
------------------------ MODULE readdir_reply_eagain ------------------------
(***************************************************************************)
(* Today's code (DirCacheFS::ListCached, TODO(coroutines)): a readdir or   *)
(* readdirplus whose listing is still not listable after its one           *)
(* population replies EAGAIN instead of the listing it read (the merge,    *)
(* F818). Put in by the configuration: ListingMerges <- ListingAsToday     *)
(* (dcfs_base.tla), which also records a population only under CanFill,    *)
(* whole.                                                                  *)
(*                                                                         *)
(* Expected: ReaddirNeverRefused is violated: a create of a name in D is   *)
(* in flight when the readdir's one population commits, so the listing is  *)
(* not recorded, and the readdir replies EAGAIN.                           *)
(***************************************************************************)
EXTENDS MC
=============================================================================
