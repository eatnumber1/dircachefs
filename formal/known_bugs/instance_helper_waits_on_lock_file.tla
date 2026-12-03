\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE instance_helper_waits_on_lock_file ------------------
(***************************************************************************)
(* Known bug: the code before step 26.46. The umount helper waited on the  *)
(* daemon's lock file in /run/dcfs, taken after the cache database's own   *)
(* flock. A daemon that shuts down lets go of the database first, but a    *)
(* killed one has its files released by the kernel one at a time, newest   *)
(* first, and the lock file had the higher descriptor: the helper returned *)
(* while the dying daemon still held the database, and the next start was  *)
(* refused ("Cache database ... is in use by another dcfs process"; under  *)
(* host CPU pressure, docs/plan/phases/26-bumpers.md, 26.46's "As found",  *)
(* 2026-10-21).                                                            *)
(*                                                                         *)
(* Re-introduced by BugHelperWaitsOnLockFile, with no other daemon of      *)
(* either database (HandStart and SecondDatabase FALSE), so that the kill  *)
(* is the only cause. Expected: HelperReturnedMeansFree is violated: A is  *)
(* killed and the kernel lets go of its lock file first; the helper opens  *)
(* it, unmounts and returns while A still holds the instance lock.         *)
(***************************************************************************)
EXTENDS instance
=============================================================================
