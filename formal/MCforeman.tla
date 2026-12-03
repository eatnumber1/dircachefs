\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE MCforeman -----------------------------
EXTENDS foreman
(***************************************************************************)
(* Finite scopes, not deployment limits: one full lifecycle; two contenders*)
(* exercise arbitration without multiplying independent child states.    *)
(***************************************************************************)
SingleLane == [r \in {1} |-> 1]
SharedLane == [r \in 1..2 |-> 1]
TwoForemen == {"A", "B"}
ClaimNext == (\E r \in Runs : Admit(r) \/ Refuse(r))
ClaimTerminal == (\A r \in Runs : x.status[r] # "new") /\ UNCHANGED vars
ClaimSpec == Init /\ [][ClaimNext \/ ClaimTerminal]_vars
(***************************************************************************)
(* Who hears a completion: the full lifecycle has one foreman, so there   *)
(* the launcher is the owner. OwnerSpec has both, A owning the work and B *)
(* a third party that may start A's held run, as Lamport started Floyd's  *)
(* held S2a review; stops, quota, crashes and services are left out.      *)
(***************************************************************************)
OwnerNext ==
    \/ \E r \in Runs :
          \/ Admit(r) \/ Hold(r) \/ Refuse(r) \/ Complete(r)
          \/ \E by \in Foremen : Start(r, by)
          \/ \E role \in Roles : Reserve(r, role)
    \/ \E id \in Ids : Spawn(id) \/ ChildExit(id)
    \/ \E n \in Notices : Deliver(n)
    \/ \E recipient \in Recipients : Wait(recipient)
    \/ Wakeable
OwnerTerminal ==
    /\ \A r \in Runs : x.status[r] \in Finals
    /\ x.children = {} /\ x.starting = {} /\ x.pending = {}
    /\ UNCHANGED vars
OwnerSpec ==
    /\ Init /\ [][OwnerNext \/ OwnerTerminal]_vars
    /\ WF_vars(Wakeable)
    /\ \A recipient \in Recipients : WF_vars(Wait(recipient))
    /\ \A r \in Runs :
           /\ WF_vars(Admit(r) \/ Refuse(r) \/ \E by \in Foremen : Start(r, by))
           /\ WF_vars(Complete(r))
           /\ \A role \in Roles : WF_vars(Reserve(r, role))
    /\ \A id \in Ids : WF_vars(Spawn(id)) /\ WF_vars(ChildExit(id))
    /\ \A n \in Notices : WF_vars(Deliver(n))
=============================================================================
