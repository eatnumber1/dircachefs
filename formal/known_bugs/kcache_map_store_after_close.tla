\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE kcache_map_store_after_close ---------------------
(***************************************************************************)
(* The code before 26.40b: the last writable RELEASE records the file's   *)
(* attributes as current and later replies carry the full timeout         *)
(* ("unknown_until_forget" off). A writable MAP_SHARED mapping outlives   *)
(* the open that made it (fs/backing-file.c:backing_file_mmap swaps the   *)
(* mapping's file for the backing one, so close(2) sends the RELEASE      *)
(* while the mapping can still store), and its stores reach the backing   *)
(* with no request: dcfs's record and what the kernel caches from it go   *)
(* stale until the kernel forgets the inode after munmap, also while the  *)
(* file is open again (a later open's drop comes before the store).       *)
(*                                                                        *)
(* Put in by Fixes without "unknown_until_forget" (every other fix on),   *)
(* with Gaps = {"map_store", "map_store_after_close"}. Expected:          *)
(* KernelServesCurrent is violated: lookup, create, the writable open,    *)
(* mmap, the release (dcfs records the fields), getattr (cached with the  *)
(* full timeout), a store.                                                *)
(***************************************************************************)
EXTENDS kcache
=============================================================================
