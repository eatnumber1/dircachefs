\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE foreman_report_identity ----------------------
EXTENDS foreman
(***************************************************************************)
(* An already acknowledged escalation must not acknowledge a later report.*)
(* Two focused paths cover blocked steps and failed clerk items separately.*)
(***************************************************************************)
SingleLane == [r \in {1} |-> 1]
VARIABLE stage
testVars == <<x, stage>>
TestInit == Init /\ stage = 0
            /\ ~x.private[1] /\ ~x.dirty[1]
Prefix ==
    CASE stage = 0 -> Admit(1)
      [] stage = 1 -> Escalate(1)
      [] stage = 2 -> Wait("Main")
      [] stage = 3 -> Wakeable
      [] stage = 4 -> Deliver(<<1, "escalation">>)
StepPath ==
    CASE stage = 5 -> RequestStop(1)
      [] stage = 6 -> EndStop(1)
      [] stage = 7 -> Report(1)
ClerkPath ==
    CASE stage = 5 -> Reserve(1, "worker")
      [] stage = 6 -> Spawn(<<1, "worker">>)
      [] stage = 7 -> ChildExit(<<1, "worker">>)
      [] stage = 8 -> Reserve(1, "reviewer")
      [] stage = 9 -> Spawn(<<1, "reviewer">>)
      [] stage = 10 -> ChildExit(<<1, "reviewer">>)
      [] stage = 11 -> Complete(1)
      [] stage = 12 -> Clerk(1, "reported")
StepNext == /\ stage < 8 /\ IF stage < 5 THEN Prefix ELSE StepPath
            /\ stage' = stage + 1
ClerkNext == /\ stage < 13 /\ IF stage < 5 THEN Prefix ELSE ClerkPath
             /\ stage' = stage + 1
StepSpec == TestInit /\ [][StepNext]_testVars
ClerkSpec == TestInit /\ [][ClerkNext]_testVars
FreshStepReport == stage = 8 =>
    /\ <<1, "step-report">> \in x.generated \cap x.pending
    /\ <<1, "step-report">> \notin x.acked
    /\ <<<<1, "step-report">>, "Main">> \notin x.heard
FreshClerkReport == stage = 13 =>
    /\ <<1, "clerk-report">> \in x.generated \cap x.pending
    /\ <<1, "clerk-report">> \notin x.acked
    /\ <<<<1, "clerk-report">>, "Main">> \notin x.heard
=============================================================================
