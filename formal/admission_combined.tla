\* SPDX-License-Identifier: MIT
------------------------ MODULE admission_combined ------------------------
(* F1030 and F1033's first candidate (Main 596): admission's refusal      *)
(* terms together, over the coordinators' turns of                         *)
(* admission_reservation_release. Production decides a turn with one      *)
(* predicate (admission.py: reserved_decision, admit, _headroom_decision);*)
(* each term had its own model with the others at zero, and pacing, the   *)
(* outage ceiling and a target above 100 were in none. Here they are one  *)
(* predicate on one pool, the Claude week, written once:                  *)
(*                                                                         *)
(*   concurrency_refusal, screen_refusal, budget_refusal (meter plus the  *)
(*   ledger's held charges plus the envelope under pool_target),          *)
(*   pace_refusal (the same draw under pace_line), priority_refusal       *)
(*   (planning's displacement, admission_policy.scarcity_refusal) and     *)
(*   _headroom_decision (the same draw plus the chain holds under         *)
(*   pool_target).                                                         *)
(*                                                                         *)
(* The base module's meter, held charges, lag and release are reused as   *)
(* they are; its Ceiling is the highest ceiling any path applies, so its  *)
(* Reserve guard never binds before the predicate here does (each path    *)
(* checks Counted + Cost against a ceiling at most Ceiling).              *)
(*                                                                         *)
(* Every turn carries one claim (Main 589, "one claim model"): none,      *)
(* deciding (passes pacing only; checked as a predicate, see Claims),     *)
(* duty (F1030: a quota-control duty with an event to cite) or outage    *)
(* (F998, while its row is open). An exempt                               *)
(* claim (duty, outage) passes pacing, the ramped ceiling, displacement   *)
(* and the chain holds; it still meets concurrency, the screen rule and   *)
(* the meter plus the other turns' held charges, under the pool's own     *)
(* limit Cap and never under the pool's target (Main 596). How a duty     *)
(* claim's event is made and consumed once is admission_quota_duty.tla's  *)
(* subject; here a claim is consumed by the admission of its turn.        *)
(*                                                                         *)
(* Time is `tick`, 0..Ticks, in one window (no reset, as in the base): the *)
(* reserve shrinks to the ramp, the last RampTicks are the ramp, and the  *)
(* pace line is the target by the share of the window gone. The chain     *)
(* holds and planning's preferred work are environment amounts, 0 or      *)
(* MaxHold, that may change or stay at any moment, with no fairness.      *)
(*                                                                         *)
(* Variant "f1030" is the design. The others each put back one mistake:   *)
(* "before" (no duty exemption: admission as it is, F888 and F1029),      *)
(* "outage100" (the exemption's ceiling is OUTAGE_CEILING, the pool's     *)
(* 100, as admission.py's outage path has it), "unheld" (the ordinary     *)
(* path skips the chain holds), "unlimited" and "unscreened" (the         *)
(* exemption passes concurrency, or the screen rule).                     *)
EXTENDS admission_reservation_release, Integers
CONSTANTS Duty, Cap, Target, PoolReserve, RampTarget, Ticks, RampTicks,
          PacingOn, Chained, Conc, MaxHold, OutageOpen, Variant
VARIABLES tick, claim, chainHold, planned, readSince
cvars == <<tick, claim, chainHold, planned, readSince>>
allVars == <<phase, done, spent, meter, held, ended, aged,
             tick, claim, chainHold, planned, readSince>>
Max(a, b) == IF a >= b THEN a ELSE b
ASSUME /\ Duty \subseteq Coordinators
       /\ Cap \in Nat /\ Target \in Nat /\ PoolReserve \in Nat
       /\ RampTarget \in Nat /\ Ticks \in Nat /\ RampTicks \in Nat
       /\ RampTicks < Ticks /\ PoolReserve <= Target
       /\ PacingOn \in BOOLEAN /\ Chained \in BOOLEAN
       /\ Conc \in Nat /\ MaxHold \in Nat /\ OutageOpen \in BOOLEAN
       /\ Variant \in {"f1030", "before", "outage100", "unheld",
                       "unlimited", "unscreened"}
       (* The base's Ceiling is the highest ceiling any path applies.     *)
       /\ Ceiling = Max(Cap, Max(Target, RampTarget))
Kinds == {"none", "deciding", "duty", "outage"}
(* The claims a turn of c may carry: a duty claim only for a duty's       *)
(* owner, an outage claim only while the outage's row is open             *)
(* (admission.py: outage_row, row_is_open). No turn carries a deciding   *)
(* claim, to keep the cells small: it only lifts pacing, and              *)
(* ExemptMonotone checks the deciding path as a predicate in every state. *)
Claims(c) == {"none"}
             \cup (IF c \in Duty THEN {"duty"} ELSE {})
             \cup (IF OutageOpen THEN {"outage"} ELSE {})
Exempt(k) == k = "outage" \/ (k = "duty" /\ Variant # "before")

(* admission.py: pool_target. The reserve is whole at the window's start  *)
(* and gone when the ramp starts (rounded down here); in the ramp, the    *)
(* ramp target.                                                            *)
InRamp == tick > Ticks - RampTicks
PoolTarget ==
    IF InRamp THEN RampTarget
    ELSE Target - (PoolReserve * (Ticks - RampTicks - tick))
                  \div (Ticks - RampTicks)
(* admission.py: pace_line, the target by the share of the window gone.   *)
PaceLine == (Target * tick) \div Ticks
(* pace_refusal paces only a chained pool, outside the ramp, while        *)
(* pace_week_pools is on, and not a deciding turn (class 1).              *)
Paced(k) == PacingOn /\ Chained /\ ~InRamp /\ k # "deciding"
Running == {c \in Coordinators : phase[c] = "running"}
ConcOK(ex) == Cardinality(Running) < Conc \/ (ex /\ Variant = "unlimited")
(* screen_refusal: on a pool no chain draws every job is taken for a      *)
(* screen, so any running job refuses.                                    *)
ScreenOK(ex) == Chained \/ Running = {} \/ (ex /\ Variant = "unscreened")
(* scarcity_refusal: the room under the ceiling beside the meter and the  *)
(* held charges, and the preferred work that fits in it (a single item:   *)
(* it is committed when it fits, else there is no witness).               *)
Room == PoolTarget - Counted
Committed == IF planned <= Room THEN planned ELSE 0
ChainHeld == IF Variant = "unheld" THEN 0 ELSE chainHold
(* The ordinary path, for a claim k that is not exempt, in admit's and    *)
(* reserved_decision's order: concurrency_refusal, screen_refusal,        *)
(* budget_refusal, pace_refusal, priority_refusal, _headroom_decision.    *)
OrdinaryOK(k) ==
    /\ ConcOK(FALSE) /\ ScreenOK(FALSE)
    /\ Counted + Cost <= PoolTarget
    /\ ~Paced(k) \/ Counted + Cost <= PaceLine
    /\ Committed = 0 \/ Committed + Cost <= Room
    /\ Counted + ChainHeld + Cost <= PoolTarget
(* The exempt path: the pool's own limit, never below its target.         *)
ExemptCeiling == IF Variant = "outage100" THEN Cap ELSE Max(Cap, PoolTarget)
ExemptOK ==
    /\ ConcOK(TRUE) /\ ScreenOK(TRUE)
    /\ Counted + Cost <= ExemptCeiling
Allowed(c) == IF Exempt(claim[c]) THEN ExemptOK ELSE OrdinaryOK(claim[c])

CInit == /\ Init
         /\ tick = 0 /\ claim = [c \in Coordinators |-> "none"]
         /\ chainHold = 0 /\ planned = 0
         /\ readSince = [c \in Coordinators |-> FALSE]
(* A turn starts waiting with one claim (foreman_session.turn_claims).    *)
CRequest(c) ==
    /\ Request(c)
    /\ \E k \in Claims(c) : claim' = [claim EXCEPT ![c] = k]
    /\ readSince' = [readSince EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<tick, chainHold, planned>>
(* reserved_decision: the base's reservation, under the whole predicate.  *)
Admit(c) ==
    /\ Reserve(c) /\ Allowed(c)
    /\ claim' = [claim EXCEPT ![c] = "none"]
    /\ UNCHANGED <<tick, chainHold, planned, readSince>>
(* A reading: the base's release, and the deferred duty turns have seen   *)
(* one (dashboard_lanes.sweep_deferred retries them after it).            *)
CRead ==
    /\ ReadMeter
    /\ readSince' = [c \in Coordinators |->
                        readSince[c] \/ (c \in Duty /\ phase[c] = "waiting")]
    /\ UNCHANGED <<tick, claim, chainHold, planned>>
Tick ==
    /\ tick < Ticks /\ tick' = tick + 1
    /\ UNCHANGED <<phase, done, spent, meter, held, ended, aged, claim,
                   chainHold, planned, readSince>>
(* A chain's queued dependent jobs, or planning's blocked preferred work, *)
(* appear or go.                                                           *)
SetHolds ==
    /\ \E h, p \in {0, MaxHold} :
        /\ <<h, p>> # <<chainHold, planned>>
        /\ chainHold' = h /\ planned' = p
    /\ UNCHANGED <<phase, done, spent, meter, held, ended, aged, tick, claim,
                   readSince>>
CComplete(c) == Complete(c) /\ UNCHANGED cvars
CAge(t) == Age(t) /\ UNCHANGED cvars
CNext == \/ CRead \/ Tick \/ SetHolds
         \/ \E c \in Coordinators : CRequest(c) \/ Admit(c) \/ CComplete(c)
         \/ \E t \in Turns : CAge(t)
(* Fairness as in the base, over the whole predicate: time passes,        *)
(* readings come, turns end and age, and a turn whose admission is        *)
(* enabled infinitely often is admitted (the drainer and the sweep retry  *)
(* a deferred turn after every reading). No fairness for the holds or     *)
(* for new turns.                                                          *)
CSpec == /\ CInit /\ [][CNext]_allVars
         /\ WF_allVars(CRead) /\ WF_allVars(Tick)
         /\ \A c \in Coordinators : /\ WF_allVars(CComplete(c))
                                    /\ SF_allVars(Admit(c))
         /\ \A t \in Turns : WF_allVars(CAge(t))

CTypeOK == /\ TypeOK
           /\ tick \in 0..Ticks /\ claim \in [Coordinators -> Kinds]
           /\ chainHold \in {0, MaxHold} /\ planned \in {0, MaxHold}
           /\ readSince \in [Coordinators -> BOOLEAN]
ConcurrencySafe == Cardinality(Running) <= Conc
ScreenSafe == ~Chained => Cardinality(Running) <= 1
(* Fits the physical meter: a free slot, no screen in the way, and the    *)
(* meter plus the other turns' held charges leave room for the envelope   *)
(* under the pool's own limit.                                             *)
Fits == ConcOK(FALSE) /\ ScreenOK(FALSE) /\ Counted + Cost <= Cap
(* (1a) F888 and F1029 cannot recur: a duty's waiting turn with an event, *)
(* which fits the physical meter, is not refused, whatever the pace line, *)
(* the ramp, the planned work and the chain holds say.                    *)
DutyAdmitted ==
    \A c \in Duty : (phase[c] = "waiting" /\ claim[c] = "duty" /\ Fits)
                    => Allowed(c)
(* (1b) Monotone: no exemption refuses a turn the ordinary path admits,   *)
(* under the same state, for either ordinary claim.                       *)
ExemptMonotone ==
    \A k \in {"none", "deciding"} : OrdinaryOK(k) => ExemptOK
(* (1c) The exemption's ceiling is never below the pool's target (Main    *)
(* 596): with a target above 100 the outage path's 100 was below it.      *)
ExemptCeilingNotBelowTarget == ExemptCeiling >= PoolTarget
(* (2) Admission's guarantee to its consumers: a duty's waiting turn with *)
(* an event is admitted, unless the spend so far leaves no room for its   *)
(* envelope under the pool's limit. The base's FitTurnAdmitted, for       *)
(* every turn, is the guarantee the consumers assume; it fails here       *)
(* (MC_admission_combined_witness_ordinary.cfg).                          *)
DutyEventuallyAdmitted ==
    \A c \in Duty :
        (phase[c] = "waiting" /\ claim[c] = "duty")
        ~> (phase[c] # "waiting" \/ spent + Cost > Cap)
(* foreman_inbox.tla's MaxDefers = 1 says "admission admits once a        *)
(* reading has changed what it sees". Not even for a duty: a reading     *)
(* releases only the charges whose lag has passed                          *)
(* (MC_admission_combined_witness_one_reading.cfg).                       *)
OneReadingSuffices ==
    \A c \in Duty :
        (/\ phase[c] = "waiting" /\ claim[c] = "duty" /\ readSince[c]
         /\ ConcOK(FALSE) /\ ScreenOK(FALSE) /\ spent + Cost <= Cap)
        => Allowed(c)
(* (3) The holds. An admission takes held room when it leaves less than *)
(* a chain hold keeps for the chain's dependent jobs (_chain_holds), or   *)
(* than the committed preferred work (scarcity_refusal's witness), under *)
(* the pool's target. The guard of Admit(c) is a state predicate, so      *)
(* each property is stated over the admissions enabled in a state rather  *)
(* than over a ghost of the admissions taken.                             *)
CanAdmit(c) ==
    /\ c \notin Paused /\ phase[c] = "waiting" /\ done[c] < MaxTurns
    /\ Counted + Cost <= Ceiling /\ Allowed(c)
TakesHeld ==
    \/ Counted + Cost + chainHold > PoolTarget
    \/ Committed > 0 /\ Counted + Cost + Committed > PoolTarget
(* Only an exempt claim takes held room. That the exempt ones do (the     *)
(* outage path drops the chain holds and displacement, and the design     *)
(* keeps it so) is MC_admission_combined_witness_held.cfg against         *)
(* HeldRoomNeverTaken.                                                    *)
HeldRoomTakenOnlyByExempt ==
    \A c \in Coordinators : CanAdmit(c) /\ TakesHeld => Exempt(claim[c])
HeldRoomNeverTaken == \A c \in Coordinators : CanAdmit(c) => ~TakesHeld
(* The ordinary path checks the chain holds (_headroom_decision) and the  *)
(* preferred work (scarcity_refusal) each beside the meter and the held   *)
(* charges, never together: MC_admission_combined_witness_double.cfg.    *)
HoldsNeverDoubleBooked ==
    \A c \in Coordinators :
        CanAdmit(c) /\ ~Exempt(claim[c])
        => Counted + Cost + chainHold + Committed <= PoolTarget
=======================================================================
