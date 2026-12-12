\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE instance_helper_opens_after_unmount -----------------
(***************************************************************************)
(* Known bug, not the code: a helper that opens the lock file at the       *)
(* device's name after the unmount instead of before it. The unmount ends  *)
(* the session, and the daemon shuts down: it removes its lock file before *)
(* it lets go of the instance lock, so the helper finds none and does not  *)
(* wait.                                                                   *)
(*                                                                         *)
(* Re-introduced by BugHelperOpensAfterUnmount, every exit orderly.        *)
(* Expected: HelperReturnedMeansFree is violated: the helper unmounts; A   *)
(* removes its lock file; the helper finds none and returns while A still  *)
(* holds the instance lock.                                                *)
(***************************************************************************)
EXTENDS instance
=============================================================================
