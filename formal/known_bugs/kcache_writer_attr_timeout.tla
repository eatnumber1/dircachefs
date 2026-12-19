\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE kcache_writer_attr_timeout ----------------------
(***************************************************************************)
(* Not today's code: a file open for writing answered with the configured *)
(* attribute timeout, where DirCacheFS::AttrTimeoutFor gives zero (the    *)
(* code before audit-races F1b). With the proposed drop at a writable     *)
(* open ("drop_at_open"), the zero timeout is what keeps every later      *)
(* reply uncached while the file is open, so that a store through a       *)
(* mapping is seen. (Without that drop the zero timeout does not apply    *)
(* at all: no reply comes after the open; limitations/                    *)
(* kcache_map_store_cached_attrs.)                                        *)
(*                                                                         *)
(* Put in by BugWriterAttrTimeout, with Fixes = {"drop_at_open"}.         *)
(* Expected: KernelServesCurrent is violated: lookup, create, a writable  *)
(* open (the drop), GETATTR (kept: the bug), mmap, a store.               *)
(***************************************************************************)
EXTENDS kcache
=============================================================================
