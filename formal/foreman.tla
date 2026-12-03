\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE foreman ------------------------------
(***************************************************************************)
(* Lifecycle contract, not a refinement proof. Main receives the user's   *)
(* stand-down; a foreman launches runs, and the dispatcher may die       *)
(* independently of detached runs. README-foreman.md states the premises. *)
(* Every run's work is foreman A's. MCforeman's OwnerSpec configurations  *)
(* override Foremen with A and B, a third party that may start A's held   *)
(* run; the two are symmetric, so one owner of the work suffices.         *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets
CONSTANTS Bug, Premise, LaneMap
Runs == DOMAIN LaneMap
Lanes == {LaneMap[r] : r \in Runs}
Roles == {"worker", "reviewer"}
Ids == Runs \X Roles
Foremen == {"A"}
WorkOwner(r) == "A"
Recipients == {"Main"} \cup Foremen
Notices == Runs \X {"complete", "ready", "finished", "escalation",
                   "step-report", "clerk-report"}
Finals == {"done", "stopped", "refused"}
LiveStates == {"active", "stopping"}
VARIABLE x
vars == <<x>>
Kids(r) == {id \in x.children : id[1] = r}
Starting(r) == {id \in x.starting : id[1] = r}
Owner(n) == CASE n[2] # "complete" -> "Main"
              [] Bug = "launcherHears" -> x.launcher[n[1]]
              [] OTHER -> WorkOwner(n[1])
ReportId(r, kind) == IF Bug = "reportAlias" THEN <<r, "escalation">>
                    ELSE <<r, kind>>
Acknowledged(n) == n \in x.acked /\ <<n, Owner(n)>> \in x.heard
Busy(r) == \E s \in Runs : LaneMap[s] = LaneMap[r]
                           /\ (s \in x.claims \/ x.status[s] \in LiveStates)
Unsafe(r) == x.private[LaneMap[r]] \/ x.dirty[LaneMap[r]]
Init ==
    /\ x \in [status : [Runs -> {"new"}], launcher : [Runs -> {"none"}],
              branch : [Lanes -> {0, 1}],
              private : [Lanes -> BOOLEAN], dirty : [Lanes -> BOOLEAN],
              fetched : [Lanes -> {FALSE}],
              carried : {FALSE}, children : {{}}, starting : {{}},
              launched : {{}}, signaled : {{}}, durable : {{}},
              pending : {{}}, heard : {{}}, generated : {{}},
              dispatcher : {TRUE}, crashed : {FALSE}, wake : {FALSE},
              standDown : {FALSE}, waiting : {{}}, acked : {{}},
              claims : {{}}, step : [Runs -> {"new"}],
              clerk : [Runs -> {"absent"}], quota : [Runs -> {"none"}],
              reset : [Runs -> {0}], source : [Runs -> {"none"}], now : {0}]
    /\ \A l \in Lanes : x.branch[l] = IF x.private[l] THEN 1 ELSE 0
TypeOK ==
    /\ x.status \in [Runs -> {"new", "held", "active", "stopping"} \cup Finals]
    /\ x.launcher \in [Runs -> Foremen \cup {"none"}]
    /\ x.branch \in [Lanes -> {0, 1}]
    /\ x.private \in [Lanes -> BOOLEAN] /\ x.dirty \in [Lanes -> BOOLEAN]
    /\ x.fetched \in [Lanes -> BOOLEAN]
    /\ x.children \subseteq Ids /\ x.starting \subseteq Ids
    /\ x.launched \subseteq Ids /\ x.signaled \subseteq Ids
    /\ x.durable \subseteq Runs
    /\ x.pending \subseteq Notices /\ x.generated \subseteq Notices
    /\ x.heard \subseteq (Notices \X Recipients)
    /\ x.acked \subseteq Notices /\ x.waiting \subseteq Recipients
    /\ x.claims \subseteq Runs
    /\ x.step \in [Runs -> {"new", "dispatched", "merged", "blocked", "reported"}]
    /\ x.clerk \in [Runs -> {"absent", "queued", "landed", "reported"}]
    /\ x.quota \in [Runs -> {"none", "blocked", "resumed", "cancelled"}]
    /\ x.reset \in [Runs -> 0..2] /\ x.now \in 0..2
    /\ x.source \in [Runs -> {"none", "reading", "error"}]
    /\ \A b \in {x.carried, x.dispatcher, x.crashed, x.wake, x.standDown} :
           b \in BOOLEAN
(***************************************************************************)
(* Intended preflight is read-only under an atomic nonblocking lane claim.*)
(* branch=1 abstracts a commit reachable only through the target branch.  *)
(* checkout reinstates unconditional checkout -B; dirty isolates the absent*)
(* dirty-tree preflight from the already implemented private-commit guard.*)
(* Launch(r, by) is foreman by launching r: Admit is the owner launching  *)
(* its own run; Hold is the owner deferring it (a quota hold); Start(r, by)*)
(* is any foreman starting the held run, the owner or a third party.      *)
(***************************************************************************)
Launch(r, by) ==
    /\ x.dispatcher /\ ~x.standDown
    /\ (~Busy(r) \/ Bug = "claim")
    /\ (~Unsafe(r) \/ Bug = "checkout"
        \/ (Bug = "dirty" /\ ~x.private[LaneMap[r]]))
    /\ x' = [x EXCEPT !.status[r] = "active", !.launcher[r] = by,
                      !.branch[LaneMap[r]] = 0,
                      !.claims = @ \cup {r}, !.step[r] = "dispatched",
                      !.carried = @ \/ x.dirty[LaneMap[r]],
                      !.durable = @ \cup {r},
                      !.pending = @ \cup {<<r, "ready">>},
                      !.generated = @ \cup {<<r, "ready">>}]
Admit(r) == x.status[r] = "new" /\ Launch(r, WorkOwner(r))
Hold(r) ==
    /\ x.status[r] = "new" /\ x.dispatcher /\ ~x.standDown
    /\ x' = [x EXCEPT !.status[r] = "held"]
Start(r, by) == x.status[r] = "held" /\ by \in Foremen /\ Launch(r, by)
Refuse(r) ==
    /\ x.status[r] \in {"new", "held"} /\ x.dispatcher
    /\ x.standDown \/ Busy(r) \/ Unsafe(r)
    /\ x' = [x EXCEPT !.status[r] = "refused",
                      !.fetched[LaneMap[r]] = @ \/ Bug = "refusal"]
(***************************************************************************)
(* start_child reserves before Popen; stop_running_children defers exit   *)
(* until registration completes. Recorded ids include run and role.       *)
(***************************************************************************)
Reserve(r, role) ==
    /\ x.status[r] = "active" /\ ~x.standDown
    /\ <<r, role>> \notin x.launched
    /\ x' = [x EXCEPT !.starting = @ \cup {<<r, role>>},
                      !.launched = @ \cup {<<r, role>>}]
Spawn(id) ==
    /\ id \in x.starting
    /\ x' = [x EXCEPT !.starting = @ \ {id}, !.children = @ \cup {id}]
RequestStop(r) ==
    /\ x.status[r] = "active"
    /\ x' = [x EXCEPT !.status[r] = "stopping",
                      !.quota[r] = IF @ = "blocked" THEN "cancelled" ELSE @]
Signal(id) ==
    /\ id \in x.children /\ x.status[id[1]] = "stopping"
    /\ id \notin x.signaled
    /\ x' = [x EXCEPT !.signaled = @ \cup {id}]
ChildExit(id) ==
    /\ id \in x.children
    /\ x.status[id[1]] = "active"
       \/ (id \in x.signaled /\ Premise # "uncooperative")
    /\ x' = [x EXCEPT !.children = @ \ {id}]
EndStop(r) ==
    /\ x.status[r] = "stopping"
    /\ (Kids(r) = {} /\ Starting(r) = {}) \/ Bug = "orphan"
    /\ x' = [x EXCEPT !.status[r] = "stopped",
                      !.step[r] = "blocked",
                      !.pending = @ \cup {<<r, "finished">>},
                      !.generated = @ \cup {<<r, "finished">>}]
Complete(r) ==
    /\ x.status[r] = "active" /\ Kids(r) = {} /\ Starting(r) = {}
    /\ x.quota[r] # "blocked"
    /\ \A role \in Roles : <<r, role>> \in x.launched
    /\ x' = [x EXCEPT !.status[r] = "done",
                      !.clerk[r] = "queued",
                      !.pending = @ \cup {<<r, "complete">>, <<r, "finished">>},
                      !.generated = @ \cup {<<r, "complete">>, <<r, "finished">>}]
Escalate(r) ==
    /\ x.status[r] = "active" /\ <<r, "escalation">> \notin x.generated
    /\ x' = [x EXCEPT !.pending = @ \cup {<<r, "escalation">>},
                      !.generated = @ \cup {<<r, "escalation">>}]
Deliver(n) ==
    /\ Bug \notin {"ack", "waiter"}
    /\ (Bug # "completion" \/ n[2] # "complete")
    /\ n \in x.pending /\ x.dispatcher /\ (x.wake \/ Bug = "lost")
    /\ Owner(n) \in x.waiting
    /\ x' = [x EXCEPT !.pending = @ \ {n},
                      !.acked = IF ~x.wake \/ Bug = "unacked"
                               THEN @ ELSE @ \cup {n},
                      !.heard = IF ~x.wake THEN @ ELSE
                          @ \cup {<<n, IF Bug = "routing" THEN "Main"
                                       ELSE Owner(n)>>}]
(***************************************************************************)
(* Delivery is the receiver's acknowledgment, not a successful CLI write. *)
(* Wait registers channel interest; it has no timeout transition.         *)
(* A single quota event and times 1,2 are finite witnesses, not durations.*)
(* A reading takes precedence when available; otherwise the error supplies*)
(* the reset. Main is not involved in ProviderReset or Resume.             *)
(***************************************************************************)
Wait(recipient) ==
    /\ recipient \notin x.waiting
    /\ x' = [x EXCEPT !.waiting = @ \cup {recipient}]
Limit(r, source, reset) ==
    /\ x.status[r] = "active" /\ x.quota[r] = "none"
    /\ <<r, "worker">> \in x.children /\ reset > x.now
    /\ x' = [x EXCEPT !.quota[r] = "blocked", !.reset[r] = reset,
                      !.source[r] = source]
ProviderReset ==
    /\ Premise # "noReset"
    /\ \E r \in Runs : x.quota[r] = "blocked" /\ x.now < x.reset[r]
    /\ x' = [x EXCEPT !.now = @ + 1]
Resume(r) ==
    /\ Bug # "quota" /\ x.quota[r] = "blocked" /\ x.now >= x.reset[r]
    /\ x' = [x EXCEPT !.quota[r] = "resumed"]
Release(r) ==
    /\ Bug # "release" /\ r \in x.claims /\ x.status[r] \in Finals
    /\ x' = [x EXCEPT !.claims = @ \ {r}]
Merge(r) ==
    /\ Bug # "step" /\ x.status[r] = "done" /\ x.step[r] = "dispatched"
    /\ x' = [x EXCEPT !.step[r] = "merged"]
Report(r) ==
    /\ Bug # "step" /\ x.step[r] = "blocked"
    /\ x' = [x EXCEPT !.step[r] = "reported",
                      !.pending = @ \cup {ReportId(r, "step-report")},
                      !.generated = @ \cup {ReportId(r, "step-report")}]
Clerk(r, outcome) ==
    /\ Bug # "clerk" /\ x.clerk[r] = "queued"
    /\ x' = [x EXCEPT !.clerk[r] = outcome,
                      !.pending = IF outcome = "reported"
                          THEN @ \cup {ReportId(r, "clerk-report")} ELSE @,
                      !.generated = IF outcome = "reported"
                          THEN @ \cup {ReportId(r, "clerk-report")} ELSE @]
(***************************************************************************)
(* Main persists stand-down independently of the dispatcher. Crash        *)
(* is dispatcher death, NOT detached run-owner death. Wakeable abstracts  *)
(* availability AND an external event redriving a saved notice.           *)
(***************************************************************************)
StandDown == ~x.standDown /\ x' = [x EXCEPT !.standDown = TRUE]
Honor(r) == x.standDown /\ Premise # "ignored" /\ RequestStop(r)
Crash ==
    /\ x.dispatcher /\ ~x.crashed
    /\ x' = [x EXCEPT !.dispatcher = FALSE, !.crashed = TRUE,
                      !.durable = IF Bug = "volatile" \/ Premise = "disk"
                                  THEN {} ELSE @]
Restart ==
    /\ ~x.dispatcher /\ Premise # "noRestart"
    /\ x' = [x EXCEPT !.dispatcher = TRUE]
Wakeable ==
    /\ ~x.wake /\ Premise \notin {"noWake", "noRedrive"}
    /\ x' = [x EXCEPT !.wake = TRUE]
ExternalWrite ==
    /\ Premise = "externalGit"
    /\ \E l \in Lanes : x.private[l] /\ x.branch[l] = 1
        /\ x' = [x EXCEPT !.branch[l] = 0]
ReusedId ==
    /\ Premise = "reusedId"
    /\ \E id \in Ids : id \notin x.children /\ id \notin x.signaled
        /\ x' = [x EXCEPT !.signaled = @ \cup {id}]
RunStep(r) ==
    Admit(r) \/ Hold(r) \/ (\E by \in Foremen : Start(r, by))
    \/ Refuse(r) \/ RequestStop(r) \/ Honor(r) \/ EndStop(r)
    \/ Complete(r) \/ Escalate(r) \/ (\E role \in Roles : Reserve(r, role))
    \/ Resume(r) \/ Release(r) \/ Merge(r) \/ Report(r)
    \/ (\E source \in {"reading", "error"}, reset \in 1..2 : Limit(r, source, reset))
    \/ (\E outcome \in {"landed", "reported"} : Clerk(r, outcome))
Next ==
    \/ \E r \in Runs : RunStep(r)
    \/ \E id \in Ids : Spawn(id) \/ Signal(id) \/ ChildExit(id)
    \/ \E n \in Notices : Deliver(n)
    \/ \E recipient \in Recipients : Wait(recipient)
    \/ ProviderReset
    \/ StandDown \/ Crash \/ Restart \/ Wakeable \/ ExternalWrite \/ ReusedId
Terminating ==
    /\ \A r \in Runs : x.status[r] \in Finals
    /\ x.children = {} /\ x.starting = {} /\ x.pending = {}
    /\ x.claims = {} /\ \A r \in Runs :
           x.clerk[r] # "queued" /\ x.step[r] \notin {"dispatched", "blocked"}
    /\ UNCHANGED vars
Spec == Init /\ [][Next \/ Terminating]_vars
(***************************************************************************)
(* Fairness is per identity to prevent aggregate-scheduler starvation.    *)
(* README-foreman.md, "Properties and fairness", justifies every named WF *)
(* assumption and explains why this stable-recovery scope needs no SF.    *)
(***************************************************************************)
FairSpec ==
    /\ Spec /\ WF_vars(Restart) /\ WF_vars(Wakeable)
    /\ WF_vars(ProviderReset)
    /\ \A recipient \in Recipients : WF_vars(Wait(recipient))
    /\ \A r \in Runs :
           WF_vars(Admit(r) \/ Refuse(r) \/ \E by \in Foremen : Start(r, by))
           /\ WF_vars(Honor(r))
           /\ WF_vars(EndStop(r)) /\ WF_vars(Complete(r))
           /\ WF_vars(Resume(r)) /\ WF_vars(Release(r))
           /\ WF_vars(Merge(r)) /\ WF_vars(Report(r))
           /\ WF_vars(\E outcome \in {"landed", "reported"} : Clerk(r, outcome))
           /\ \A role \in Roles : WF_vars(Reserve(r, role))
    /\ \A id \in Ids : WF_vars(Spawn(id)) /\ WF_vars(Signal(id))
                          /\ WF_vars(ChildExit(id))
    /\ \A n \in Notices : WF_vars(Deliver(n))
LaneExclusive ==
    \A l \in Lanes : Cardinality({r \in Runs : LaneMap[r] = l
                                      /\ x.status[r] \in LiveStates}) <= 1
BranchSafe == \A l \in Lanes : x.private[l] => x.branch[l] = 1
TreeSafe == ~x.carried
NoOrphans == \A id \in x.children \cup x.starting :
                x.status[id[1]] \in LiveStates
NoticeRouting == \A entry \in x.heard : entry[2] = Owner(entry[1])
NoticeRetained == x.generated = x.pending \cup {e[1] : e \in x.heard}
HandoffDurable == \A r \in Runs :
                     x.status[r] \in LiveStates => r \in x.durable
RefusalUnchanged == [] [\A r \in Runs :
    (x.status[r] \in {"new", "held"} /\ x'.status[r] = "refused") =>
       x' = [x EXCEPT !.status[r] = "refused"]]_vars
StopExact == [] [\A id \in x'.signaled \ x.signaled :
                    id \in x.children /\ x.status[id[1]] = "stopping"]_vars
StopsFinish == \A r \in Runs :
    (x.status[r] = "stopping") ~> (x.status[r] = "stopped")
StandDownHonored == x.standDown ~> (\A r \in Runs : x.status[r] \in Finals)
NoticesEventuallyHeard == \A n \in Notices :
    (n \in x.generated) ~> (<<n, Owner(n)>> \in x.heard)
DeliveredOnlyAcknowledged == {e[1] : e \in x.heard} = x.acked
QuotaRecorded == \A r \in Runs : x.quota[r] = "blocked" =>
                    x.reset[r] > 0 /\ x.source[r] \in {"reading", "error"}
EveryMessageAcknowledged == \A n \in Notices :
    (n \in x.generated) ~> (n \in x.acked)
WaitingReceiverReads == \A n \in Notices :
    (n \in x.pending /\ Owner(n) \in x.waiting) ~> (n \in x.acked)
QuotaEventuallyResumes == \A r \in Runs :
    (x.quota[r] = "blocked") ~> (x.quota[r] \in {"resumed", "cancelled"})
EveryStepEnds == \A r \in Runs :
    (x.step[r] = "dispatched") ~>
       (x.step[r] = "merged" \/ (x.step[r] = "reported"
                                 /\ Acknowledged(<<r, "step-report">>)))
EveryClaimReleased == \A r \in Runs : (r \in x.claims) ~> (r \notin x.claims)
EveryCompletionAcknowledged == \A r \in Runs :
    (<<r, "complete">> \in x.generated) ~>
       (<<<<r, "complete">>, Owner(<<r, "complete">>)>> \in x.heard)
OwnerHearsCompletion == \A r \in Runs :
    (<<r, "complete">> \in x.generated) ~>
       (<<<<r, "complete">>, WorkOwner(r)>> \in x.heard)
EveryClerkItemEnds == \A r \in Runs : (x.clerk[r] = "queued") ~>
    (x.clerk[r] = "landed" \/ (x.clerk[r] = "reported"
                               /\ Acknowledged(<<r, "clerk-report">>)))
=============================================================================
