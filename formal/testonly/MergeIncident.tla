\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE MergeIncident ----------------------------
(***************************************************************************)
(* Finite ready incident: no future reds or external repair. Ownership is  *)
(* the record's fixing step, not a human. See README.md, "Owned-red progress"*)
(* and docs/rules/process/broken-main-blocks-merges.md for the contract.     *)
(***************************************************************************)
EXTENDS mergegate_owned

ISteps == {"F246", "F247"}
ITargets == {"t246", "t247"}
IFixes == [s \in ISteps |-> IF s = "F246" THEN {"t246"} ELSE {"t247"}]
IGlobal == [s \in ISteps |-> TRUE]
IDocs == [s \in ISteps |-> FALSE]

(***************************************************************************)
(* The wider safety slice adds affected-only, global-only and docs merges. *)
(* Unlike IGlobal's two global owners, SGlobal reuses the owner names with *)
(* F246 global and F247 non-global for deliberate decision diversity. See  *)
(* README.md, "Owned-red progress"; this is not the same incident again.   *)
(* Keep attempts out of SafetyNext: toggling every subset's fairness bit   *)
(* would multiply a safety-only graph without testing another decision.     *)
(***************************************************************************)
SSteps == ISteps \cup {"aff", "glob", "doc"}
SFixes == [s \in SSteps |-> IF s \in ISteps THEN IFixes[s] ELSE {}]
SAffects == [s \in SSteps |->
    CASE s = "F246" -> {"t246"}
      [] s = "F247" -> {"t247"}
      [] s \in {"aff", "doc"} -> {"t246"}
      [] OTHER -> {}]
SGlobal == [s \in SSteps |-> s \in {"F246", "glob"}]
SDocs == [s \in SSteps |-> s = "doc"]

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

SingletonStep(g) ==
    /\ Cardinality(g) = 1
    /\ \E s \in g : Step(s)

MergeStep(g) == GroupStep(g)

(***************************************************************************)
(* Refusal flips a bit so fair attempts cannot be vacuous stutters. This   *)
(* same fairness admits the old refusal cycle and forces the ready group.   *)
(***************************************************************************)
Attempt(g) ==
    /\ MergeStep(g)
    /\ attempts' = [attempts EXCEPT ![g] = ~@]
    /\ UNCHANGED mainGreen

ObserveMain(t) ==
    /\ t \notin mainGreen
    /\ GreenAt(t, landed)
    /\ mainGreen' = mainGreen \cup {t}
    /\ UNCHANGED <<vars, attempts>>

Clear(t) ==
    /\ t \in mainGreen
    /\ ClearGreenRed(Owner(t), mainGreen)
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

SafetyNext ==
    \/ (\E g \in Groups : GroupStep(g)) /\ UNCHANGED <<attempts, mainGreen>>
    \/ \E t \in Targets : ObserveMain(t) \/ Clear(t)
    \/ UNCHANGED incidentVars
SafetySpec == IncidentInit /\ [][SafetyNext]_incidentVars

IncidentTypeOK ==
    /\ TypeOK
    /\ attempts \in [Groups -> BOOLEAN]
    /\ mainGreen \subseteq Targets
    /\ \A t \in mainGreen : GreenAt(t, landed)

OwnedRedClears == \A t \in Targets : (t \in red) ~> (t \notin red)

NoNonGreenClear == [][red \ red' \subseteq mainGreen]_incidentVars

GlobalBlockersRespected ==
    \A g \in Groups :
        (~GroupDocs(g) /\ GroupGlobal(g)
         /\ (\E t \in red : fixer[t] \notin g)) => ~GroupAllowed(g)

SingletonAgreement ==
    \A s \in Sups : GroupBlocking({s}) = Blocking(s)
                    /\ GroupDecided({s}) = Decided(s)

NoPartialPublish == landed = {} /\ mainGreen = {} /\ red = Targets

(***************************************************************************)
(* Mutations isolate the obligations without adding tool trace events.     *)
(* InterferingGreen makes individual branches pass but the combination fail:*)
(* a content conflict a correct combined-tip validation must reject.        *)
(***************************************************************************)
BlindClear(t) ==
    /\ ClearRed(Owner(t)) /\ red' = red \ {t}
    /\ UNCHANGED <<attempts, mainGreen>>
NoExemption(g) ==
    {t \in red : t \in GroupAffects(g) \/ GroupGlobal(g)} = {}
GlobalBypass(g) == GroupGlobal(g) \/ GroupDecided(g) = {}
InterferingGreen(t, tip) == Owner(t) \in tip /\ ~ISteps \subseteq tip
IndividualGreen(g) == \A s \in g : \A t \in Fixes[s] : GreenAt(t, {s})
=============================================================================
