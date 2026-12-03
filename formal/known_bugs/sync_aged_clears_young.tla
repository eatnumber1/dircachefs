\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE sync_aged_clears_young -----------------------
(***************************************************************************)
(* Not the code, and not historical (step 25.28f): WrittenFileSync =       *)
(* "aged" under ext4, arm A, every fset a write (FSetWrites), and a sync   *)
(* point that clears F's row without fsyncing F while F's write is still   *)
(* younger than the kernel's writeback horizon                             *)
(* (SyncTrustsClock <- SyncTrustsClockWhenYoung): it takes the kernel's    *)
(* writeback to come before the next power loss, which nothing promises    *)
(* (wb_check_old_data_flush only runs every dirty_writeback_interval,      *)
(* fs/fs-writeback.c:2273 (Linux v6.18)).                                  *)
(*                                                                         *)
(* Expected: CrashSafe is violated: F's write (its row "mut", young), a    *)
(* create in D, the sync point (D's row drives it: a row of F that no step *)
(* covers drives none, PeriodicPointHasWork): F's write still young, it    *)
(* skips F's fsync, and ClearDirty takes F's row out with F's new          *)
(* attributes, at normal durability; a power loss before KernelWriteback   *)
(* may keep that database (the clear's durable point is CacheDurable, any  *)
(* time after) and lose F's write (FileOK). The fixed model holds in these *)
(* bounds: MC_sync_ext4_a_aged has them (and more).                        *)
(***************************************************************************)
EXTENDS MC

SyncTrustsClockWhenYoung(r) == r.kind = "sync" /\ r.fyoung
=============================================================================
