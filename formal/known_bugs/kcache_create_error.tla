\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE kcache_create_error -------------------------
(***************************************************************************)
(* The code before kcache-drops: a create whose backing syscall made the  *)
(* object but whose probe of it failed replies the probe's error          *)
(* ("error_paths" off). The kernel drops its negative dentry on EEXIST    *)
(* only (create_new_entry, fuse_atomic_open), so it serves ENOENT for a   *)
(* name the backing has. (12.20a review, case 3a.)                        *)
(*                                                                        *)
(* Put in by Fixes without "error_paths" (every other fix on), with Gaps  *)
(* = {"create_error"}. Expected: KernelServesCurrent is violated: lookup  *)
(* (negative), a create that fails after its syscall.                     *)
(***************************************************************************)
EXTENDS kcache
=============================================================================
