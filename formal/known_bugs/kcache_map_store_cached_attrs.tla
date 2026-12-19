\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE kcache_map_store_cached_attrs --------------------
(***************************************************************************)
(* The code before kcache-drops: a writable OPEN replies without dropping *)
(* the kernel's cached attributes of the file ("drop_at_open" off).       *)
(* fuse_open keeps them, and a writable MAP_SHARED mapping marks the      *)
(* access time alone stale (fuse_file_accessed), so the stores through it *)
(* change the modify fields while a statx that does not ask for the       *)
(* access time (statx(STATX_MTIME), ls -l) is served the old mtime. The   *)
(* writer's zero timeout never applies: no reply comes after the open.    *)
(* (12.20a review, case 1.)                                               *)
(*                                                                        *)
(* Put in by Fixes without "drop_at_open" (every other fix on), with Gaps *)
(* = {"map_store"}. Expected: KernelServesCurrent is violated: lookup,    *)
(* create (fields cached), the writable open, mmap (the access time       *)
(* alone), a store.                                                       *)
(***************************************************************************)
EXTENDS kcache
=============================================================================
