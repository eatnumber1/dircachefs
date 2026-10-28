\* SPDX-License-Identifier: MIT
---------------------------- MODULE MergeIncident ----------------------------
(***************************************************************************)
(* A finite incident under the existing mergegate decision rules. Both     *)
(* fixes are ready and sufficient, but change global inputs. Ownership is  *)
(* the record's fixing step, not the operator's human identity. See         *)
(* docs/rules/process/broken-main-blocks-merges.md.                          *)
(*                                                                         *)
(* No future red generations or external repairs: a target becomes green   *)
(* only after its fixing step lands. ObserveMain stands for a successful   *)
(* test at published main, not a branch test. The actor contract guards     *)
(* ClearRed; merge_lane.clear_red does not enforce that contract today.     *)
(* Attempts flip a bit even on refusal, so fairness requires real attempts *)
(* rather than imposing vacuous fairness on Refuse's unchanged state.       *)
(***************************************************************************)
EXTENDS mergegate

ISteps == {"F246", "F247"}
ITargets == {"t246", "t247"}
IFixes == [s \in ISteps |-> IF s = "F246" THEN {"t246"} ELSE {"t247"}]
IGlobal == [s \in ISteps |-> TRUE]
IDocs == [s \in ISteps |-> FALSE]

Groups == (SUBSET Sups) \ {{}}
Owner(t) == CHOOSE s \in Sups : t \in Fixes[s]

VARIABLES attempts, mainGreen
incidentVars == <<vars, attempts, mainGreen>>

IncidentInit ==
    /\ red = Targets
    /\ fixer = [t \in Targets |-> Owner(t)]
    /\ landed = {}
    /\ bad = {}
    /\ attempts = [g \in Groups |-> FALSE]
    /\ mainGreen = {}

Attempt(g) ==
    /\ Cardinality(g) = 1
    /\ \E s \in g : Step(s)
    /\ attempts' = [attempts EXCEPT ![g] = ~@]
    /\ UNCHANGED mainGreen

ObserveMain(t) ==
    /\ t \notin mainGreen
    /\ Owner(t) \in landed
    /\ mainGreen' = mainGreen \cup {t}
    /\ UNCHANGED <<vars, attempts>>

Clear(t) ==
    /\ t \in mainGreen
    /\ ClearRed(Owner(t))
    /\ red' = red \ {t}
    /\ UNCHANGED <<attempts, mainGreen>>

IncidentNext ==
    \/ \E g \in Groups : Attempt(g)
    \/ \E t \in Targets : ObserveMain(t) \/ Clear(t)
    \/ red = {} /\ UNCHANGED incidentVars

FairMerges ==
    /\ \A g \in Groups : WF_incidentVars(Attempt(g))
    /\ \A t \in Targets : WF_incidentVars(ObserveMain(t))
    /\ \A t \in Targets : WF_incidentVars(Clear(t))

IncidentSpec == IncidentInit /\ [][IncidentNext]_incidentVars /\ FairMerges

IncidentTypeOK ==
    /\ TypeOK
    /\ attempts \in [Groups -> BOOLEAN]
    /\ mainGreen \subseteq Targets
    /\ \A t \in mainGreen : Owner(t) \in landed

OwnedRedClears == \A t \in Targets : (t \in red) ~> (t \notin red)
=============================================================================
