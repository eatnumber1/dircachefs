\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE kcache_setflags_no_drop ------------------------
(***************************************************************************)
(* The code before a104c9078: FS_IOC_SETFLAGS (or FS_IOC_FSSETXATTR)      *)
(* replies without dropping the kernel's cached attributes, which         *)
(* fs/fuse/ioctl.c:fuse_fileattr_set keeps, so a stat(2) after a chattr    *)
(* shows the ctime from before it, for as long as the attribute timeout   *)
(* (with an effectively infinite one, until the inode is evicted): the    *)
(* note's first gap (docs/plan/notes/kernel-cache-invalidation-          *)
(* 2026-10-17.md, item 1).                                                 *)
(*                                                                         *)
(* Put in by BugNoSetflagsDrop. Expected: KernelServesCurrent is violated: *)
(* a LOOKUP of n1 caches o1's attributes; SETFLAGS of o1 changes them on  *)
(* the backing and the kernel keeps the old ones.                         *)
(***************************************************************************)
EXTENDS kcache
=============================================================================
