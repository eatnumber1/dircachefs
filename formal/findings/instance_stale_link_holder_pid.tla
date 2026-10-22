\* SPDX-License-Identifier: MIT
-------------------- MODULE instance_stale_link_holder_pid --------------------
(***************************************************************************)
(* Finding: the candidate design of the 26.46 review (CandidateHolderPid)  *)
(* does not close findings/instance_stale_link. While the instance lock is *)
(* held, the helper takes its holder's pid and waits on a pidfd for that   *)
(* process's exit. With A dead and B holding the lock, the holder is B,    *)
(* and the helper waits on B as before. (Without B, MC_instance.cfg's      *)
(* bounds, the candidate passes every property.)                           *)
(*                                                                         *)
(* Expected: WaitsOnlyOnOwn is violated, by the same steps as              *)
(* instance_stale_link: the helper's probe finds B holding the lock and    *)
(* waits on B's exit.                                                      *)
(***************************************************************************)
EXTENDS instance
=============================================================================
