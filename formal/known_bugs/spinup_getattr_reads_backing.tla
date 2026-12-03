\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE spinup_getattr_reads_backing --------------------
(***************************************************************************)
(* Not the code (step 25.28g): a getattr of D that refreshes D's          *)
(* attributes even when the cache has them (DirCacheFS::Getattr calling    *)
(* RefreshAttrs whatever FreshAttr finds).                                 *)
(*                                                                         *)
(* Put in by GAFrom <- GAFromAlwaysStat, in MC_spinup_meta.cfg's          *)
(* configuration. Expected: NoSpinup is violated: the disk idle and the   *)
(* kernel's caches empty, a getattr arrives, and its statx of D misses    *)
(* D's inode in the kernel's caches and reads it from the disk.           *)
(***************************************************************************)
EXTENDS spinup

GAFromAlwaysStat(p, r) ==
    /\ NoServe /\ Syscall(p, [r EXCEPT !.pc = "GA_stat", !.snap = seq])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp
=============================================================================
