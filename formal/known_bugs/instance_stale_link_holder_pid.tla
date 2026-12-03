\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE instance_stale_link_holder_pid -------------------
(***************************************************************************)
(* Known bug: the candidate design of the 26.46 review                     *)
(* (CandidateHolderPid) does not close                 *)
(* instance_stale_link: while the instance lock is held, the helper waits  *)
(* on a pidfd of its holder; with A dead and B holding the lock, that is   *)
(* B. Settle asks CandidateHolderPid first, so BugStaleLink does not       *)
(* matter here and is FALSE. Expected: WaitsOnlyOnOwn is violated, by the  *)
(* steps of instance_stale_link (formal/README.md has them).               *)
(***************************************************************************)
EXTENDS instance
=============================================================================
