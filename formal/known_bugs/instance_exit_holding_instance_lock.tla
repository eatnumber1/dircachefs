\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE instance_exit_holding_instance_lock -----------------
(***************************************************************************)
(* Known bug, not the code: a daemon whose orderly exit (a shutdown, a     *)
(* dead mount's end, a failed start) leaves its instance lock to the       *)
(* kernel's teardown instead of letting go of it in its own code before    *)
(* the process exits. What (b) rests on: the kernel lets go of an exiting  *)
(* process's descriptors one at a time, in any order, so the lock file's   *)
(* flock may go first. Expected, every exit orderly:                       *)
(* HelperReturnedMeansFree is violated: A shuts down after the unmount     *)
(* without letting go of the instance lock; the kernel lets go of its lock *)
(* file first; the helper returns while A's instance lock is still held.   *)
(***************************************************************************)
EXTENDS instance
=============================================================================
