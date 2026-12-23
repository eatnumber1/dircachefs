\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE spinup_limits ----------------------------
(***************************************************************************)
(* What the backing disk's spin-ups are not (spinup.tla). Each             *)
(* configuration expects TLC's counterexample:                             *)
(*                                                                         *)
(*  - spinup_strictatime_writeback, spinup_relatime_writeback,             *)
(*    NoWritebackSpinup: F open (a cold open, every kernel cache warm: no  *)
(*    I/O), a read served from the page cache (KRead: no I/O) stamps F's   *)
(*    access time in memory; the disk idles; the kernel's writeback of the *)
(*    inode spins it up. Under relatime the first read since F changed (or *)
(*    in a day) does it. dcfs passes the read through and cannot stop it;  *)
(*    only noatime does (README.md, "Limitations").                        *)
(*  - spinup_noatime_open_sync, NoBarrierSpinup: under noatime too, an    *)
(*    open of F whose attributes were unknown (a cold cache: no copy to    *)
(*    compare with) ends with a release that marks F's row dirty, atime   *)
(*    only; the dirtytime expiry passes (AtimeExpiry), and the periodic    *)
(*    sync point runs (SyncDue): its syncfs flushes the idle disk.         *)
(*  - spinup_dir_relatime, DirSpinOnce: D's first listing spins the disk   *)
(*    up and stamps D's access time (iterate_dir, Linux v6.18); the disk   *)
(*    idles; the writeback spins it up again.                              *)
(***************************************************************************)
EXTENDS spinup
=============================================================================
