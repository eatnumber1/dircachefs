\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE cachefs_wal_log_not_rewritten --------------------
(***************************************************************************)
(* Known bug (row F4192): a start on the boot where an fsync of the WAL    *)
(* has failed, with no record of that, does not write the WAL's bytes over *)
(* it (OpenCacheDatabase). Re-introduced by BugWalNotRewritten. TLC's      *)
(* trace: a commit; an fsync of the WAL fails; dcfs is killed before it    *)
(* records that; the next start's checkpoint takes the WAL for durable, and*)
(* a crash tears the page that it copies, with no frame on the disk to     *)
(* mend it. Expected: CrashSound is violated.                              *)
(***************************************************************************)
EXTENDS cachefs_wal
=============================================================================
