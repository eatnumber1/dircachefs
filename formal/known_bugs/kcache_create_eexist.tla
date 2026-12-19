\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE kcache_create_eexist ------------------------
(***************************************************************************)
(* The code before kcache-drops: CreatedButNotCompleted's EEXIST without  *)
(* a drop of D's attributes ("error_paths" off). The kernel drops the     *)
(* negative dentry, but an error reply runs no fuse_dir_changed, so D's   *)
(* mtime stays as it was. (12.20a review, case 3b.)                       *)
(*                                                                        *)
(* Put in by Fixes without "error_paths" (every other fix on), with Gaps  *)
(* = {"create_eexist"}. Expected: KernelServesCurrent is violated:        *)
(* lookup, GETATTR of D, a create that replies EEXIST after its syscall.  *)
(***************************************************************************)
EXTENDS kcache
=============================================================================
