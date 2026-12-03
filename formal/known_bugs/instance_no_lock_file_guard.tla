\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE instance_no_lock_file_guard ----------------------
(***************************************************************************)
(* Known bug, not the code: a start that makes its link without waiting    *)
(* for the lock file of an exiting daemon of the same device number        *)
(* (HoldDaemonLock waits on it: anonymous device numbers are given out     *)
(* again as soon as a mount is unmounted). The exiting daemon then removes *)
(* the new daemon's link as it shuts down, and the new daemon's helper     *)
(* would find none and not wait.                                           *)
(*                                                                         *)
(* Re-introduced by BugNoLockFileGuard, with C, a daemon of a second       *)
(* database (SecondDatabase). Expected: LinkedToOwn is violated: C takes   *)
(* its instance lock; the helper unmounts A, freeing d1; C mounts on d1    *)
(* and makes its link while A has not yet shut down; A's shutdown removes  *)
(* the link of d1, which is C's.                                           *)
(***************************************************************************)
EXTENDS instance
=============================================================================
