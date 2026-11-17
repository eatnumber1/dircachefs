\* SPDX-License-Identifier: MIT
--------------------- MODULE admission_quota_duty ---------------------
(* F1030 (russ, 2026-11-17: "yes to exempting agents controlling quota  *)
(* from being gated by pools they control. We need to be careful to     *)
(* avoid timers here though or it'll burn through quota."). One quota-  *)
(* control duty (load balancing, quota planning and admission, a pool   *)
(* meter) whose turns draw the pools Draws and which controls the pools *)
(* Controls. The design: a turn of the duty passes the burn controls of *)
(* the pools it controls when it cites an event, and each event is      *)
(* consumed by the one admission that cites it. Concurrency, the screen *)
(* rule and the pool's own limit still refuse.                           *)
(*                                                                       *)
(* The burn controls (admission.py: pace_refusal, the reserve-ramped    *)
(* ceiling of pool_target, priority_refusal's displacement by planned   *)
(* work, _chain_holds) are one environment bit per pool, `burn`, which  *)
(* may refuse at any moment: an over-approximation of controls that     *)
(* move with time, with other demand and with the meters. Events come   *)
(* from outside the exempt turns (a message from Main, russ or a turn   *)
(* that paid the burn controls; the idle-pool event, once per record    *)
(* and episode; a meter crossing a line, once per line and window) or   *)
(* from a message an exempt turn sends, which wakes its addressee but   *)
(* exempts nothing. A timer (a cron row, an agent's own wake) wakes the *)
(* duty and cites no event. A run the turn starts inherits the turn's   *)
(* claim (DCFS_WORK_CLAIMS), whose events the turn has consumed. Every  *)
(* job costs one unit on each pool it draws, so a count of exempt       *)
(* admissions is the exempt spend on each drawn pool.                    *)
(*                                                                       *)
(* Variant is "f1030" for the design; the others each put back one bug: *)
(* "before" (no exemption: the starvations of F888 and F1029), "timer"  *)
(* (a timer's wake exempts), "twice" (admission consumes no event, as   *)
(* F998's claim stays good while its row is open), "leak" (the          *)
(* exemption covers a pool the duty does not control), "chain" (a       *)
(* message from an exempt turn exempts its addressee), "unlimited" and  *)
(* "unscreened" (the exemption also passes concurrency, or the screen   *)
(* rule).                                                                *)
EXTENDS Naturals, FiniteSets
CONSTANTS Pools, Draws, Controls, Chained, Limit, Quota, MaxEvents,
          MaxTimers, MaxKids, MaxOthers, Variant
VARIABLES burn, used, running, others, nEv, evStatus, evKind, evOutside,
          duty, turnExempt, turnCites, wake, nTimers, kid, kidClaim, nKids,
          nOthers, uses, uncited, exempted, passed
vars == <<burn, used, running, others, nEv, evStatus, evKind, evOutside,
          duty, turnExempt, turnCites, wake, nTimers, kid, kidClaim, nKids,
          nOthers, uses, uncited, exempted, passed>>
ASSUME /\ Draws \subseteq Pools /\ Controls \subseteq Pools
       /\ Chained \subseteq Pools
       /\ Limit \in Nat /\ Quota \in Nat /\ MaxEvents \in Nat
       /\ MaxTimers \in Nat /\ MaxKids \in Nat /\ MaxOthers \in Nat
       /\ Variant \in {"f1030", "before", "timer", "twice", "leak",
                       "chain", "unlimited", "unscreened"}
Ev == 1..MaxEvents
Kinds == {"message", "idle", "crossing"}
Pending == {e \in Ev : evStatus[e] = "pending"}
(* The events that justify an exemption: those from outside the exempt  *)
(* turns ("chain": every event).                                         *)
Exempting(e) == evOutside[e] \/ Variant = "chain"
(* The events the duty's next turn cites: every pending exempting one,  *)
(* since a turn reads its whole inbox (foreman_session.batch).           *)
Claim == {e \in Pending : Exempting(e)}
(* An exempt job passes the burn controls of the pools its duty         *)
(* controls ("leak": of every pool it draws).                            *)
Covered(p, ex) == ex /\ (p \in Controls \/ Variant = "leak")
BurnPasses(S, ex) == \A p \in S : ~burn[p] \/ Covered(p, ex)
(* Concurrency, the screen rule on a pool no chain draws               *)
(* (admission.screen_refusal: there every job is taken for a screen)    *)
(* and the pool's own limit; "unlimited" and "unscreened" let an exempt *)
(* job past one of the first two.                                        *)
Physical(S, ex) ==
    \A p \in S :
        /\ running[p] < Limit \/ (ex /\ Variant = "unlimited")
        /\ p \in Chained \/ running[p] = 0 \/ (ex /\ Variant = "unscreened")
        /\ used[p] < Quota
(* A turn is exempt when it has an event to cite ("timer": also when a  *)
(* timer woke it).                                                       *)
TurnMayExempt == /\ Variant # "before"
                 /\ Claim # {} \/ (Variant = "timer" /\ wake)
(* The run waiting to start cites the events of its inherited claim     *)
(* that are still pending: none, since the turn consumed them, unless   *)
(* admission consumes nothing ("twice").                                 *)
KidCites == {e \in kidClaim : evStatus[e] = "pending"}
KidMayExempt == Variant # "before" /\ KidCites # {}
(* Admission consumes the events an admitted job cites ("twice": none). *)
Consumed(cites) ==
    [e \in Ev |-> IF e \in cites /\ Variant # "twice" THEN "consumed"
                  ELSE evStatus[e]]
Draw(S) == [p \in Pools |-> IF p \in S THEN used[p] + 1 ELSE used[p]]
Hold(S) == [p \in Pools |-> IF p \in S THEN running[p] + 1 ELSE running[p]]
Free(S) == [p \in Pools |-> IF p \in S THEN running[p] - 1 ELSE running[p]]
(* The bookkeeping of an admission: who cited what, and the burn        *)
(* controls an exemption passed.                                         *)
Record(ex, cites, S) ==
    /\ uses' = [e \in Ev |-> IF e \in cites THEN uses[e] + 1 ELSE uses[e]]
    /\ uncited' = IF ex /\ cites = {} THEN uncited + 1 ELSE uncited
    /\ exempted' = IF ex THEN exempted + 1 ELSE exempted
    /\ passed' = passed \cup {p \in S : ex /\ burn[p]}

Init == /\ burn = [p \in Pools |-> FALSE]
        /\ used = [p \in Pools |-> 0] /\ running = [p \in Pools |-> 0]
        /\ others = [p \in Pools |-> 0]
        /\ nEv = 0 /\ evStatus = [e \in Ev |-> "unborn"]
        /\ evKind = [e \in Ev |-> "message"]
        /\ evOutside = [e \in Ev |-> FALSE]
        /\ duty = "idle" /\ turnExempt = FALSE /\ turnCites = {}
        /\ wake = FALSE /\ nTimers = 0
        /\ kid = "none" /\ kidClaim = {} /\ nKids = 0 /\ nOthers = 0
        /\ uses = [e \in Ev |-> 0] /\ uncited = 0 /\ exempted = 0
        /\ passed = {}

(* The environment's events for the duty: a message from outside the   *)
(* exempt turns, an idle-pool episode (deferred_launch.idle_pools, told *)
(* once per record and episode) or a meter crossing a line (once per    *)
(* line and window: use only rises inside a window).                     *)
Produce(k) ==
    /\ nEv < MaxEvents
    /\ nEv' = nEv + 1
    /\ evStatus' = [evStatus EXCEPT ![nEv + 1] = "pending"]
    /\ evKind' = [evKind EXCEPT ![nEv + 1] = k]
    /\ evOutside' = [evOutside EXCEPT ![nEv + 1] = TRUE]
    /\ UNCHANGED <<burn, used, running, others, duty, turnExempt,
                   turnCites, wake, nTimers, kid, kidClaim, nKids, nOthers,
                   uses, uncited, exempted, passed>>
(* A cron row or an agent's own wake: it may make work, never a claim.  *)
TimerWake ==
    /\ nTimers < MaxTimers /\ ~wake
    /\ wake' = TRUE /\ nTimers' = nTimers + 1
    /\ UNCHANGED <<burn, used, running, others, nEv, evStatus, evKind,
                   evOutside, duty, turnExempt, turnCites, kid, kidClaim,
                   nKids, nOthers, uses, uncited, exempted, passed>>
(* Pacing, the ramp ceiling, displacement or a chain hold starts or     *)
(* stops refusing on pool p.                                             *)
Burn(p) ==
    /\ burn' = [burn EXCEPT ![p] = ~@]
    /\ UNCHANGED <<used, running, others, nEv, evStatus, evKind, evOutside,
                   duty, turnExempt, turnCites, wake, nTimers, kid,
                   kidClaim, nKids, nOthers, uses, uncited, exempted,
                   passed>>
(* Admission of the duty's turn: a fresh decision at each try (the      *)
(* drainer's, or the sweep's retry of a deferred turn), which consumes  *)
(* every pending event, since the turn reads them all.                   *)
AdmitDuty ==
    LET ex == TurnMayExempt
        cites == IF ex THEN Claim ELSE {}
    IN /\ duty = "idle" /\ (Pending # {} \/ wake)
       /\ Physical(Draws, ex) /\ BurnPasses(Draws, ex)
       /\ duty' = "running" /\ turnExempt' = ex /\ turnCites' = cites
       /\ evStatus' = Consumed(Pending)
       /\ wake' = FALSE
       /\ used' = Draw(Draws) /\ running' = Hold(Draws)
       /\ Record(ex, cites, Draws)
       /\ UNCHANGED <<burn, others, nEv, evKind, evOutside, nTimers, kid,
                      kidClaim, nKids, nOthers>>
(* The turn queues a message to a duty's owner (in this one-duty model, *)
(* its own): an event from an exempt turn is not from outside.           *)
DutySend ==
    /\ duty = "running" /\ nEv < MaxEvents
    /\ nEv' = nEv + 1
    /\ evStatus' = [evStatus EXCEPT ![nEv + 1] = "pending"]
    /\ evKind' = [evKind EXCEPT ![nEv + 1] = "message"]
    /\ evOutside' = [evOutside EXCEPT ![nEv + 1] = ~turnExempt]
    /\ UNCHANGED <<burn, used, running, others, duty, turnExempt,
                   turnCites, wake, nTimers, kid, kidClaim, nKids, nOthers,
                   uses, uncited, exempted, passed>>
(* The turn starts a run, which inherits its claim (DCFS_WORK_CLAIMS).  *)
DutySpawn ==
    /\ duty = "running" /\ kid = "none" /\ nKids < MaxKids
    /\ kid' = "waiting" /\ kidClaim' = turnCites /\ nKids' = nKids + 1
    /\ UNCHANGED <<burn, used, running, others, nEv, evStatus, evKind,
                   evOutside, duty, turnExempt, turnCites, wake, nTimers,
                   nOthers, uses, uncited, exempted, passed>>
DutyEnd ==
    /\ duty = "running"
    /\ duty' = "idle" /\ turnExempt' = FALSE /\ turnCites' = {}
    /\ running' = Free(Draws)
    /\ UNCHANGED <<burn, used, others, nEv, evStatus, evKind, evOutside,
                   wake, nTimers, kid, kidClaim, nKids, nOthers, uses,
                   uncited, exempted, passed>>
AdmitKid ==
    LET ex == KidMayExempt
        cites == IF ex THEN KidCites ELSE {}
    IN /\ kid = "waiting"
       /\ Physical(Draws, ex) /\ BurnPasses(Draws, ex)
       /\ kid' = "running"
       /\ evStatus' = Consumed(cites)
       /\ used' = Draw(Draws) /\ running' = Hold(Draws)
       /\ Record(ex, cites, Draws)
       /\ UNCHANGED <<burn, others, nEv, evKind, evOutside, duty,
                      turnExempt, turnCites, wake, nTimers, kidClaim, nKids,
                      nOthers>>
KidEnd ==
    /\ kid = "running"
    /\ kid' = "none" /\ kidClaim' = {} /\ running' = Free(Draws)
    /\ UNCHANGED <<burn, used, others, nEv, evStatus, evKind, evOutside,
                   duty, turnExempt, turnCites, wake, nTimers, nKids,
                   nOthers, uses, uncited, exempted, passed>>
(* Other work on pool p: it pays every control.                         *)
OtherStart(p) ==
    /\ nOthers < MaxOthers
    /\ Physical({p}, FALSE) /\ BurnPasses({p}, FALSE)
    /\ others' = [others EXCEPT ![p] = @ + 1] /\ nOthers' = nOthers + 1
    /\ used' = Draw({p}) /\ running' = Hold({p})
    /\ UNCHANGED <<burn, nEv, evStatus, evKind, evOutside, duty,
                   turnExempt, turnCites, wake, nTimers, kid, kidClaim,
                   nKids, uses, uncited, exempted, passed>>
OtherEnd(p) ==
    /\ others[p] > 0
    /\ others' = [others EXCEPT ![p] = @ - 1] /\ running' = Free({p})
    /\ UNCHANGED <<burn, used, nEv, evStatus, evKind, evOutside, duty,
                   turnExempt, turnCites, wake, nTimers, kid, kidClaim,
                   nKids, nOthers, uses, uncited, exempted, passed>>

Next == \/ \E k \in Kinds : Produce(k)
        \/ TimerWake
        \/ \E p \in Pools : Burn(p) \/ OtherStart(p) \/ OtherEnd(p)
        \/ AdmitDuty \/ DutySend \/ DutySpawn \/ DutyEnd
        \/ AdmitKid \/ KidEnd
(* Fairness only for what ends and for the duty's admission: the burn   *)
(* controls may refuse for ever, and no event need come.                 *)
Spec == /\ Init /\ [][Next]_vars
        /\ WF_vars(AdmitDuty) /\ WF_vars(DutyEnd) /\ WF_vars(KidEnd)
        /\ \A p \in Pools : WF_vars(OtherEnd(p))

TypeOK == /\ burn \in [Pools -> BOOLEAN]
          /\ used \in [Pools -> 0..Quota]
          /\ running \in [Pools -> Nat] /\ others \in [Pools -> Nat]
          /\ nEv \in 0..MaxEvents
          /\ evStatus \in [Ev -> {"unborn", "pending", "consumed"}]
          /\ evKind \in [Ev -> Kinds] /\ evOutside \in [Ev -> BOOLEAN]
          /\ duty \in {"idle", "running"} /\ turnExempt \in BOOLEAN
          /\ turnCites \subseteq Ev /\ wake \in BOOLEAN
          /\ nTimers \in 0..MaxTimers
          /\ kid \in {"none", "waiting", "running"} /\ kidClaim \subseteq Ev
          /\ nKids \in 0..MaxKids /\ nOthers \in 0..MaxOthers
          /\ uses \in [Ev -> Nat] /\ uncited \in Nat
          /\ exempted \in Nat /\ passed \subseteq Pools
(* No job is exempt without an event to cite. The only job here with    *)
(* none is a turn a timer woke, so this is: no timer's turn is exempt.  *)
NoTimerExemption == uncited = 0
(* Every event an exemption cites is consumed by it, and cited once:    *)
(* with NoTimerExemption, every exempt job traces to its own event.     *)
ExemptTracesToEvent ==
    \A e \in Ev : /\ uses[e] <= 1
                  /\ uses[e] = 1 => evStatus[e] = "consumed"
(* An exemption passes only the burn controls of a pool the duty        *)
(* controls.                                                             *)
ExemptOnlyControlled == passed \subseteq Controls
(* F888 and F1029 cannot recur: a turn with an event to cite, which     *)
(* concurrency, the screen rule, the pool's limit and the burn controls *)
(* of the pools the duty does not control all let through, is not       *)
(* refused by the burn controls of the pools it controls.                *)
DutyNotStarved ==
    (/\ duty = "idle" /\ Claim # {}
     /\ Physical(Draws, FALSE) /\ BurnPasses(Draws \ Controls, FALSE))
    => BurnPasses(Draws, TurnMayExempt)
ConcurrencySafe == \A p \in Pools : running[p] <= Limit
ScreenSafe == \A p \in Pools \ Chained : running[p] <= 1
QuotaSafe == \A p \in Pools : used[p] <= Quota
(* The bound: exempt admissions, each a unit of spend on every pool the *)
(* duty draws, are at most the events from outside the exempt turns.    *)
(* Timers add none, and exempt turns make none, so with no event from   *)
(* outside the duty spends nothing exempt.                               *)
OutsideEvents == {e \in Ev : evStatus[e] # "unborn" /\ evOutside[e]}
ExemptSpendBounded == exempted <= Cardinality(OutsideEvents)
(* With every pool it draws under its control, an event from outside is *)
(* served, unless a pool the duty draws is at its own limit.             *)
QuotaOut == \E p \in Draws : used[p] >= Quota
EventServed ==
    \A e \in Ev : (evStatus[e] = "pending" /\ evOutside[e])
                  ~> (evStatus[e] = "consumed" \/ QuotaOut)
=======================================================================
