\* SPDX-License-Identifier: MIT
------------------------ MODULE admission_combined ------------------------
(* F1030 and F1033 (Main 596, 623): admission's refusal terms as the one  *)
(* predicate tools/agents/admission.py:reserved_decision decides a turn   *)
(* with, on one pool, over the turns of                                   *)
(* formal/admission_reservation_release.tla. Each turn carries one claim: *)
(* none, deciding, duty (F1030) or outage (F998, F1001). An exempt claim  *)
(* passes pacing, the ramped target, displacement and the chain holds,    *)
(* and still meets concurrency, the screen rule and the pool's own limit, *)
(* never below its target. Variant "f1030" is the design; each other puts *)
(* back one mistake. The terms, the bounds, the variants and the results: *)
(* docs/plan/notes/f1030-quota-duty.md, "Main 596".                       *)
EXTENDS admission_reservation_release, Integers
CONSTANTS Duty, OutageRow, Cap, Target, PoolReserve, RampTarget, Ticks,
          RampTicks, PacingOn, Chained, Conc, MaxHold, OutageOpen, Variant,
          ClassOne, Classless, Launches, CreditPool, PaceGate
VARIABLES tick, claim, chainHold, planned, readSince
cvars == <<tick, claim, chainHold, planned, readSince>>
allVars == <<phase, done, spent, meter, held, ended, aged,
             tick, claim, chainHold, planned, readSince>>
Max(a, b) == IF a >= b THEN a ELSE b
ASSUME /\ Duty \subseteq Coordinators /\ OutageRow \subseteq Coordinators
       /\ Cap \in Nat /\ Target \in Nat /\ PoolReserve \in Nat
       /\ RampTarget \in Nat /\ Ticks \in Nat /\ RampTicks \in Nat
       /\ RampTicks < Ticks /\ PoolReserve <= Target
       /\ PacingOn \in BOOLEAN /\ Chained \in BOOLEAN
       /\ Conc \in Nat /\ MaxHold \in Nat /\ OutageOpen \in BOOLEAN
       /\ Variant \in {"f1030", "before", "outage100", "unheld",
                       "unlimited", "unscreened", "nolimit", "unpaced",
                       "deciding_unheld", "unplanned", "outage_leak"}
       /\ ClassOne \subseteq Coordinators /\ Classless \subseteq Coordinators
       /\ ClassOne \cap Classless = {} /\ Launches \subseteq Coordinators
       /\ CreditPool \in BOOLEAN
       /\ PaceGate \in {"deciding", "code", "week", "turnsPassed"}
       (* The base's Ceiling is above every path's, so that its Reserve   *)
       (* guard never decides and each path's own ceiling is checked.     *)
       /\ Ceiling > Max(Cap, Max(Target, RampTarget))
Kinds == {"none", "deciding", "duty", "outage"}
(* The claims a turn of c may carry: a duty claim only for a duty's       *)
(* owner; an outage claim only while the outage's row is open, and only   *)
(* for a turn launched for that row (tools/agents/admission.py:outage_row *)
(* and tools/agents/admission.py:row_is_open; F1001). No turn carries a   *)
(* deciding claim, to keep the cells small: it only lifts pacing, and     *)
(* ExemptMonotone and DecidingLiftsPacingOnly check the deciding path as  *)
(* a predicate.                                                           *)
Claims(c) == {"none"}
             \cup (IF c \in Duty THEN {"duty"} ELSE {})
             \cup (IF OutageOpen /\ (c \in OutageRow \/ Variant = "outage_leak")
                   THEN {"outage"} ELSE {})
Exempt(k) == k = "outage" \/ (k = "duty" /\ Variant # "before")

(* tools/agents/admission.py:pool_target. The reserve is whole at the     *)
(* window's start and gone when the ramp starts (rounded down here); in   *)
(* the ramp, the ramp target.                                             *)
InRamp == tick > Ticks - RampTicks
PoolTarget ==
    IF InRamp THEN RampTarget
    ELSE Target - (PoolReserve * (Ticks - RampTicks - tick))
                  \div (Ticks - RampTicks)
(* tools/agents/admission.py:pace_line, the target by the share of the    *)
(* window gone.                                                           *)
PaceLine == (Target * tick) \div Ticks
(* F1213: the deciding claims the pace line exempts. A coordinator's jobs  *)
(* are of class 1 (ClassOne), of no class, their checks naming no         *)
(* coordinator (Classless), or of class 2 or worse (the rest); launches   *)
(* (Launches) or turns. CreditPool says whether the pool is the API       *)
(* credit. "deciding", the design's gate, passes every deciding claim.    *)
(* "code" is the code's stopgap (Main 877): on the credit                 *)
(* tools/agents/admission.py:claim_pace_exempt, class 1 or no class;      *)
(* elsewhere tools/agents/admission.py:claim_week_pace_exempt, which also *)
(* passes a launch of any class. Each other gate puts back one mistake:   *)
(* "week" the other pools' gate on the credit, "turnsPassed" a turn       *)
(* passed at any class off the credit.                                    *)
PassesGate(c) ==
    CASE PaceGate = "deciding" -> TRUE
      [] PaceGate = "turnsPassed" /\ ~CreditPool -> TRUE
      [] PaceGate \in {"code", "turnsPassed"} /\ CreditPool
         -> c \in ClassOne \cup Classless
      [] OTHER -> c \in ClassOne \cup Classless \cup Launches
(* tools/agents/admission.py:pace_refusal paces only a chained pool,      *)
(* outside the ramp, while                                                *)
(* tools/agents/config/admission.toml:pace_week_pools is on, and not a    *)
(* deciding claim the gate passes.                                        *)
Paced(c, k) ==
    PacingOn /\ Chained /\ ~InRamp /\ ~(k = "deciding" /\ PassesGate(c))
Running == {c \in Coordinators : phase[c] = "running"}
ConcOK(ex) == Cardinality(Running) < Conc \/ (ex /\ Variant = "unlimited")
(* tools/agents/admission.py:screen_refusal: on a pool no chain draws     *)
(* every job is taken for a screen, so any running job refuses.           *)
ScreenOK(ex) == Chained \/ Running = {} \/ (ex /\ Variant = "unscreened")
(* tools/agents/admission_policy.py:scarcity_refusal: the room under the  *)
(* target beside the meter and the held charges, and the preferred work   *)
(* that fits in it (a single item: it is committed when it fits, else     *)
(* there is no witness).                                                  *)
Room == PoolTarget - Counted
Committed == IF planned <= Room THEN planned ELSE 0
ChainHeld == IF Variant = "unheld" THEN 0 ELSE chainHold
(* Whether claim k meets the holds: "deciding_unheld" lets a deciding     *)
(* claim skip them, as if its exemption from pacing reached further.      *)
Holds(k) == ~(k = "deciding" /\ Variant = "deciding_unheld")
(* The ordinary path, for a claim k that is not exempt, in the order of   *)
(* tools/agents/admission.py:admit and                                    *)
(* tools/agents/admission.py:reserved_decision:                           *)
(* tools/agents/admission.py:concurrency_refusal,                         *)
(* tools/agents/admission.py:screen_refusal,                              *)
(* tools/agents/admission.py:budget_refusal,                              *)
(* tools/agents/admission.py:pace_refusal,                                *)
(* tools/agents/admission.py:priority_refusal and                         *)
(* tools/agents/admission.py:_headroom_decision. UnpacedOK(k) is every     *)
(* term but the pace line's; c's class and kind only pick the gate.       *)
UnpacedOK(k) ==
    /\ ConcOK(FALSE) /\ ScreenOK(FALSE)
    /\ Counted + Cost <= PoolTarget
    /\ \/ ~Holds(k) \/ Variant = "unplanned"
       \/ Committed = 0 \/ Committed + Cost <= Room
    /\ ~Holds(k) \/ Counted + ChainHeld + Cost <= PoolTarget
OrdinaryOK(c, k) ==
    /\ UnpacedOK(k)
    /\ ~Paced(c, k) \/ Variant = "unpaced" \/ Counted + Cost <= PaceLine
(* The exempt path: the pool's own limit, never below its target.         *)
ExemptCeiling == IF Variant = "outage100" THEN Cap ELSE Max(Cap, PoolTarget)
ExemptOK ==
    /\ ConcOK(TRUE) /\ ScreenOK(TRUE)
    /\ Variant = "nolimit" \/ Counted + Cost <= ExemptCeiling
Allowed(c) == IF Exempt(claim[c]) THEN ExemptOK ELSE OrdinaryOK(c, claim[c])

CInit == /\ Init
         /\ tick = 0 /\ claim = [c \in Coordinators |-> "none"]
         /\ chainHold = 0 /\ planned = 0
         /\ readSince = [c \in Coordinators |-> FALSE]
(* A turn starts waiting with one claim                                   *)
(* (tools/agents/foreman_session.py:turn_claims).                         *)
CRequest(c) ==
    /\ Request(c)
    /\ \E k \in Claims(c) : claim' = [claim EXCEPT ![c] = k]
    /\ readSince' = [readSince EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<tick, chainHold, planned>>
(* tools/agents/admission.py:reserved_decision: the base's reservation,   *)
(* under the whole predicate.                                             *)
Admit(c) ==
    /\ Reserve(c) /\ Allowed(c)
    /\ claim' = [claim EXCEPT ![c] = "none"]
    /\ UNCHANGED <<tick, chainHold, planned, readSince>>
(* A reading: the base's release, and the deferred duty turns have seen   *)
(* one (tools/agents/dashboard_lanes.py:sweep_deferred retries them after *)
(* it).                                                                   *)
CRead ==
    /\ ReadMeter
    /\ readSince' = [c \in Coordinators |->
                        readSince[c] \/ (c \in Duty /\ phase[c] = "waiting")]
    /\ UNCHANGED <<tick, claim, chainHold, planned>>
Tick ==
    /\ tick < Ticks /\ tick' = tick + 1
    /\ UNCHANGED <<phase, done, spent, meter, held, ended, aged, claim,
                   chainHold, planned, readSince>>
(* A chain's queued dependent jobs, or planning's blocked preferred       *)
(* work, appear or go.                                                    *)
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
(* enabled infinitely often is admitted (the drainer and the sweep        *)
(* retry a deferred turn after every reading). No fairness for the        *)
(* holds or for new turns.                                                *)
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
(* under the pool's own limit.                                            *)
Fits == ConcOK(FALSE) /\ ScreenOK(FALSE) /\ Counted + Cost <= Cap
(* (1a) F888 and F1029 cannot recur: a duty's waiting turn with an        *)
(* event, which fits the physical meter, is not refused, whatever the     *)
(* pace line, the ramp, the planned work and the chain holds say.         *)
DutyAdmitted ==
    \A c \in Duty : (phase[c] = "waiting" /\ claim[c] = "duty" /\ Fits)
                    => Allowed(c)
(* (1b) Monotone: no exemption refuses a turn the ordinary path admits,   *)
(* under the same state, for either ordinary claim.                       *)
ExemptMonotone ==
    \A c \in Coordinators, k \in {"none", "deciding"} :
        OrdinaryOK(c, k) => ExemptOK
(* (1c) The exemption's ceiling is never below the pool's target (Main    *)
(* 596). True by its definition in the design; it fails only in           *)
(* outage100, where the ceiling is the pool's 100 under a target above.   *)
ExemptCeilingNotBelowTarget == ExemptCeiling >= PoolTarget
(* (2) Admission's guarantee to its consumers: a duty's waiting turn with *)
(* an event is admitted, unless the spend so far leaves no room for its   *)
(* envelope under the pool's limit. The base's FitTurnAdmitted, for every *)
(* turn, is the guarantee the consumers assume; it fails here             *)
(* (formal/MC_admission_combined_witness_ordinary.cfg).                   *)
DutyEventuallyAdmitted ==
    \A c \in Duty :
        (phase[c] = "waiting" /\ claim[c] = "duty")
        ~> (phase[c] # "waiting" \/ spent + Cost > Cap)
(* formal/foreman_inbox.tla:MaxDefers = 1 says "admission admits once a   *)
(* reading has changed what it sees". Not even for a duty: a reading      *)
(* releases only the charges whose lag has passed                         *)
(* (formal/MC_admission_combined_witness_one_reading.cfg).                *)
OneReadingSuffices ==
    \A c \in Duty :
        (/\ phase[c] = "waiting" /\ claim[c] = "duty" /\ readSince[c]
         /\ ConcOK(FALSE) /\ ScreenOK(FALSE) /\ spent + Cost <= Cap)
        => Allowed(c)
(* The guard of Admit(c) is a state predicate, so the properties below    *)
(* are stated over the admissions enabled in a state rather than over a   *)
(* ghost of the admissions taken.                                         *)
CanAdmit(c) ==
    /\ c \notin Paused /\ phase[c] = "waiting" /\ done[c] < MaxTurns
    /\ Counted + Cost <= Ceiling /\ Allowed(c)
(* (1d) An exempt admission stays under the pool's own limit, or its      *)
(* target where that is higher. The base's CeilingSafe cannot fail in     *)
(* these cells (the spend is at most 4 under a Ceiling of 8); this is     *)
(* the limit's check.                                                     *)
ExemptWithinLimit ==
    \A c \in Coordinators :
        CanAdmit(c) /\ Exempt(claim[c])
        => Counted + Cost <= Max(Cap, PoolTarget)
(* (1e) Only an exempt claim passes the pool's target or, where pacing    *)
(* applies to an ordinary claim, the pace line.                           *)
OrdinaryUnderTargetAndPace ==
    \A c \in Coordinators :
        CanAdmit(c) /\ ~Exempt(claim[c])
        => /\ Counted + Cost <= PoolTarget
           /\ Paced(c, claim[c]) => Counted + Cost <= PaceLine
(* (1f) A deciding claim lifts pacing and nothing else: where it would    *)
(* be admitted, the target, the chain holds and the committed preferred   *)
(* work are met.                                                          *)
DecidingLiftsPacingOnly ==
    \A c \in Coordinators :
        OrdinaryOK(c, "deciding")
        => /\ Counted + Cost + chainHold <= PoolTarget
           /\ Committed = 0 \/ Committed + Cost <= Room
(* (1g) F1001: an outage claim reaches only a turn launched for its row.  *)
OutageOnlyForItsRow ==
    \A c \in Coordinators : claim[c] = "outage" => c \in OutageRow
(* (3) The holds. An admission takes held room when it leaves less than a *)
(* chain hold keeps for the chain's dependent jobs                        *)
(* (tools/agents/admission.py:_chain_holds), or than the committed        *)
(* preferred work (tools/agents/admission_policy.py:scarcity_refusal's    *)
(* witness), under the pool's target.                                     *)
TakesHeld ==
    \/ Counted + Cost + chainHold > PoolTarget
    \/ Committed > 0 /\ Counted + Cost + Committed > PoolTarget
(* Only an exempt claim takes held room. That the exempt ones do (the     *)
(* outage path drops the chain holds and displacement, and the design     *)
(* keeps it so) is formal/MC_admission_combined_witness_held.cfg against  *)
(* HeldRoomNeverTaken.                                                    *)
HeldRoomTakenOnlyByExempt ==
    \A c \in Coordinators : CanAdmit(c) /\ TakesHeld => Exempt(claim[c])
HeldRoomNeverTaken == \A c \in Coordinators : CanAdmit(c) => ~TakesHeld
(* The ordinary path checks the chain holds                               *)
(* (tools/agents/admission.py:_headroom_decision) and the preferred work  *)
(* (tools/agents/admission_policy.py:scarcity_refusal) each beside the    *)
(* meter and the held charges, never together:                            *)
(* formal/MC_admission_combined_witness_double.cfg.                       *)
HoldsNeverDoubleBooked ==
    \A c \in Coordinators :
        CanAdmit(c) /\ ~Exempt(claim[c])
        => Counted + Cost + chainHold + Committed <= PoolTarget
(* (4) F1213, the code's class gate (PaceGate "code"). No turn here       *)
(* carries a deciding claim (Claims), so each property judges the         *)
(* predicate with one, for every coordinator. PaceDue is where the pace   *)
(* line applies to a claim the gate does not pass.                        *)
PaceDue == PacingOn /\ Chained /\ ~InRamp
(* (4a) Off the credit, a deciding turn of class 2 or worse is held by    *)
(* the pace line. Fails in "turnsPassed".                                 *)
WeekGateHeld ==
    ~CreditPool
    => \A c \in Coordinators \ (ClassOne \cup Classless \cup Launches) :
           PaceDue /\ OrdinaryOK(c, "deciding") => Counted + Cost <= PaceLine
(* (4b) Off the credit, a deciding launch of any class, and a deciding    *)
(* job of class 1 or of no class, passes it: every other term admits it.  *)
WeekGatePasses ==
    ~CreditPool
    => \A c \in ClassOne \cup Classless \cup Launches :
           UnpacedOK("deciding") => OrdinaryOK(c, "deciding")
(* (4c) On the credit, a deciding job of class 2 or worse, a launch too,  *)
(* is held by the pace line. Fails in "week".                             *)
CreditGateHeld ==
    CreditPool
    => \A c \in Coordinators \ (ClassOne \cup Classless) :
           PaceDue /\ OrdinaryOK(c, "deciding") => Counted + Cost <= PaceLine
(* (4d) On the credit, a deciding job of class 1 or of no class passes    *)
(* it.                                                                    *)
CreditGatePasses ==
    CreditPool
    => \A c \in ClassOne \cup Classless :
           UnpacedOK("deciding") => OrdinaryOK(c, "deciding")
(* (4e) On every pool, a claim that does not decide is held by the pace   *)
(* line whatever its class or kind: both gates pass only a deciding one.  *)
UndecidedHeld ==
    \A c \in Coordinators :
        PaceDue /\ OrdinaryOK(c, "none") => Counted + Cost <= PaceLine
=======================================================================
