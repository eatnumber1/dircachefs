\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------- MODULE instance_release_lock_file_in_user_code ---------------
(***************************************************************************)
(* Known bug, not the code: a daemon that closes its lock file's           *)
(* descriptor in its own code as it removes the file at shutdown, then     *)
(* goes on to close its database and let go of its instance lock. The      *)
(* helper, waiting for that file's flock, is granted it while the daemon   *)
(* still runs. What MakerStopped rests on: once its lock file is at the    *)
(* device's name a daemon never closes that descriptor; only the kernel's  *)
(* teardown lets go of its flock (PublishDaemonFiles leaks it). Expected:  *)
(* MakerStopped is violated: the helper opens A's lock file and unmounts;  *)
(* A removes and closes it; the helper returns while A runs.               *)
(***************************************************************************)
EXTENDS instance
=============================================================================
