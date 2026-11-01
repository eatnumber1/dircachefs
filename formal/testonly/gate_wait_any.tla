\* SPDX-License-Identifier: MIT
---------------------------- MODULE gate_wait_any ----------------------------
(***************************************************************************)
(* The cost of the order (tools/agents/README.md, "What the order costs"): *)
(* the claim at the head of the line keeps admission and blocks in flock   *)
(* on the first unit it found occupied, so a unit that another holder lets *)
(* go of meanwhile stands idle until that one call returns. Three light    *)
(* gates on two units: gates 1 and 2 hold one unit each, gate 3 waits on   *)
(* unit 0, and gate 2 lets go of unit 1. NoUnitIdleWhileClaimWaits: a      *)
(* unit that is free while a claim waits is one that claim's waits are     *)
(* blocked on, so the kernel hands it to the waiter.                       *)
(***************************************************************************)
EXTENDS MCgate

W111 == <<1, 1, 1>>

\* The units a waiting gate's blocking flock calls wait on: the first unit it
\* found occupied.
Watched(s) == {sc[s].tgt}

NoUnitIdleWhileClaimWaits ==
    \A s \in Sups, u \in Units :
        pc[s] = "waiting" /\ Free(s, u) => u \in Watched(s)
=============================================================================
