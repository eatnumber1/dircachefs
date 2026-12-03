\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE instance_helper_opens_after_unmount ------------------
(***************************************************************************)
(* Known bug, not the code: a helper that opens the database through the   *)
(* link after the unmount instead of before it (step 26.46's design,       *)
(* queued, opens it first). The unmount ends the session, and the daemon   *)
(* shuts down: it removes its link before it lets go of the instance lock, *)
(* so the helper finds no link and does not wait.                          *)
(*                                                                         *)
(* Re-introduced by BugHelperOpensAfterUnmount. Expected:                  *)
(* HelperReturnedMeansFree is violated: the helper unmounts; A removes its *)
(* link; the helper finds none and returns while A still holds the         *)
(* instance lock.                                                          *)
(***************************************************************************)
EXTENDS instance
=============================================================================
