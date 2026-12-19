\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE kcache_setattr_error ------------------------
(***************************************************************************)
(* The code before kcache-drops: a SETATTR whose size change succeeds and *)
(* whose next backing call fails (backing.cc:SetAttrFd) replies the error *)
(* without dropping the file's attributes ("error_paths" off).            *)
(* fuse_do_setattr marks nothing on an error but EINTR, so the old size   *)
(* stays served. (12.20a review, case 3c.)                                *)
(*                                                                        *)
(* Put in by Fixes without "error_paths" (every other fix on), with Gaps  *)
(* = {"setattr_error"}. Expected: KernelServesCurrent is violated:        *)
(* lookup, create, a setattr that fails after changing the size.          *)
(***************************************************************************)
EXTENDS kcache
=============================================================================
