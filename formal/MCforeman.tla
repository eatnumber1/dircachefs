\* SPDX-License-Identifier: MIT
----------------------------- MODULE MCforeman -----------------------------
EXTENDS foreman
(***************************************************************************)
(* Finite scopes, not deployment limits: one full lifecycle; two contenders*)
(* exercise arbitration without multiplying independent child states.    *)
(***************************************************************************)
SingleLane == [r \in {1} |-> 1]
SharedLane == [r \in 1..2 |-> 1]
SeparateLanes == [r \in 1..2 |-> r]
ClaimNext == (\E r \in Runs : Admit(r) \/ Refuse(r))
ClaimTerminal == (\A r \in Runs : x.status[r] # "new") /\ UNCHANGED vars
ClaimSpec == Init /\ [][ClaimNext \/ ClaimTerminal]_vars
=============================================================================
