\* SPDX-License-Identifier: MIT
---------------------- MODULE admission_dispatch_pace -----------------------
(* F1263 and F1264: a coordinator's turn passes the week pool's pace     *)
(* line while a worker pool it routes to sits idle, under the ceiling    *)
(* and the chain holds, bounded by Main's two rules; pools a job draws   *)
(* together (Draws) are one slot, a pool whose route refuses every job   *)
(* (Blocked) is never idle, and a pool the turn itself draws (SelfDraws, *)
(* for SelfDrawer's turns) is no slot for it. Bound 2 is per             *)
(* coordinator: one exempt turn that feeds nothing bars every pool until *)
(* a turn of it launches on any.                                         *)
(* formal/README-admission-dispatch-pace.md has the rule, how admission  *)
(* knows each part, the variants and the code map.                       *)
EXTENDS Integers, FiniteSets

CONSTANTS Coordinators, WorkerPools, Draws, Blocked, SelfDrawer, SelfDraws,
          Feeders, Holder, Hold, Target, Ticks, Cost, Variant
ASSUME /\ Feeders \subseteq Coordinators /\ Holder \in Coordinators
       /\ SelfDrawer \in Coordinators /\ SelfDraws \subseteq WorkerPools
       /\ Draws \subseteq ((SUBSET WorkerPools) \ {{}})
       /\ UNION Draws = WorkerPools /\ Blocked \subseteq WorkerPools
       /\ Hold \in Nat /\ Target \in Nat /\ Ticks \in Nat \ {0}
       /\ Cost \in Nat \ {0}
       /\ Variant \in {"exempt", "paced", "anyTurn", "unbounded",
                       "sharedSlot", "neverFeeds", "noPrune", "perPool",
                       "routeBlind", "perPoolFed", "selfBlind"}

(* turn[c]: "none", no turn of c runs; "line", one admitted under the    *)
(* line; "any", one "anyTurn" exempted for no pool; or the worker pool   *)
(* c's exempt turn is exempt for. launched[c]: the pools c's running     *)
(* turn launched on. unfed[c]: the pools of c's exempt turns that        *)
(* launched nothing, until a turn of c launches on any worker pool       *)
(* ("perPoolFed": on that pool). alive[c]: the drainer of c's turn runs. *)
VARIABLES tick, used, queued, turn, launched, unfed, busy, room, alive
vars == <<tick, used, queued, turn, launched, unfed, busy, room, alive>>

Feeds(c) == IF c \in Feeders THEN WorkerPools ELSE {}
(* admission.py:pace_line, the target by the share of the week gone; the *)
(* job is compared with the larger of it and its own cost (F1082).       *)
Line == LET share == (Target * tick) \div Ticks
        IN IF share > Cost THEN share ELSE Cost
(* The hold a turn of c counts under the ceiling: the holder spends its  *)
(* own.                                                                  *)
HeldFor(c) == IF c = Holder THEN 0 ELSE Hold
UnderCeiling(c) == used + Cost + HeldFor(c) <= Target
UnderLine == used + Cost <= Line
(* The pools a worker job on w draws with it: those of every draw set    *)
(* that has w (admission.py:co_drawn).                                   *)
Covers(w) == UNION {d \in Draws : w \in d}
(* The slots an exempt turn for w holds: all of Covers(w); "perPool"     *)
(* holds w's alone.                                                      *)
Slots(w) == IF Variant = "perPool" THEN {w} ELSE Covers(w)
Holds(c) == IF turn[c] \in WorkerPools THEN Slots(turn[c]) ELSE {}
(* "routeBlind" counts a pool whose route refuses every job as drawable. *)
Drawable(w) == Variant = "routeBlind" \/ w \notin Blocked
(* The pools c's own turn draws, whose one slot it takes itself          *)
(* (admission.py: the job's draws).                                      *)
Own(c) == IF c = SelfDrawer THEN SelfDraws ELSE {}
(* Bound (1): w is no pool c's own turn draws, every pool a job on w     *)
(* would draw has room and a drawable route, and no running job, open    *)
(* exempt turn or c's turn itself holds a slot of it ("selfBlind" leaves *)
(* out c's turn on the pools drawn with w, as the code before F1264's    *)
(* full rule did).                                                       *)
Free(c, w) == /\ w \notin Own(c)
              /\ \A v \in Covers(w) : room[v] /\ Drawable(v)
              /\ Variant = "selfBlind" \/ Covers(w) \cap Own(c) = {}
              /\ \A v \in Slots(w) :
                     /\ ~busy[v]
                     /\ Variant = "sharedSlot"
                        \/ \A d \in Coordinators : v \notin Holds(d)
(* Bound (2): not while an exempt turn of c fed nothing; "perPoolFed"    *)
(* bars only the pools drawn with such a turn's pool.                    *)
Fed(c, w) == IF Variant = "perPoolFed" THEN Slots(w) \cap unfed[c] = {}
             ELSE unfed[c] = {}
Eligible(c, w) == /\ Free(c, w)
                  /\ Variant = "neverFeeds" \/ Fed(c, w)
Waiting(c) == queued[c] /\ turn[c] = "none"
Dispatching(c) == Waiting(c) /\ \E w \in WorkerPools : Eligible(c, w)

Init == /\ tick = 0 /\ used = 0
        /\ queued = [c \in Coordinators |-> FALSE]
        /\ turn = [c \in Coordinators |-> "none"]
        /\ launched = [c \in Coordinators |-> {}]
        /\ unfed = [c \in Coordinators |-> {}]
        /\ busy = [w \in WorkerPools |-> FALSE]
        /\ room \in [WorkerPools -> BOOLEAN]
        /\ alive = [c \in Coordinators |-> TRUE]
Tick == /\ tick < Ticks /\ tick' = tick + 1
        /\ UNCHANGED <<used, queued, turn, launched, unfed, busy, room,
                       alive>>
(* A message reaches c's inbox about the work it has.                    *)
Arrive(c) == /\ ~queued[c] /\ queued' = [queued EXCEPT ![c] = TRUE]
             /\ UNCHANGED <<tick, used, turn, launched, unfed, busy, room,
                            alive>>
(* admission.py:admit admits c's turn: under the ceiling and the line;   *)
(* or over the line, exempt for a pool it is eligible for                *)
(* (week_pace_exempt), under the ceiling still. It spends Cost of the    *)
(* seat.                                                                 *)
Start(c) ==
    /\ Waiting(c) /\ used <= Target
    /\ \/ UnderCeiling(c) /\ UnderLine
          /\ turn' = [turn EXCEPT ![c] = "line"]
       \/ /\ ~UnderLine /\ Variant \notin {"paced", "anyTurn"}
          /\ Variant = "unbounded" \/ UnderCeiling(c)
          /\ \E w \in WorkerPools :
                 Eligible(c, w) /\ turn' = [turn EXCEPT ![c] = w]
       \/ /\ ~UnderLine /\ Variant = "anyTurn" /\ UnderCeiling(c)
          /\ turn' = [turn EXCEPT ![c] = "any"]
    /\ used' = used + Cost /\ queued' = [queued EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<tick, launched, unfed, busy, room, alive>>
(* c's running turn launches a worker job whose model draws the pools of *)
(* d, which its work routes to; every pool of d admits it.               *)
Launch(c, d) ==
    /\ turn[c] # "none" /\ alive[c] /\ d \subseteq Feeds(c)
    /\ \A v \in d : ~busy[v] /\ room[v] /\ v \notin Blocked
    /\ busy' = [v \in WorkerPools |-> busy[v] \/ v \in d]
    /\ launched' = [launched EXCEPT ![c] = @ \cup d]
    /\ UNCHANGED <<tick, used, queued, turn, unfed, room, alive>>
(* c's turn closes: a launch on any worker pool feeds every pool of c,   *)
(* and an exempt turn that launched nothing leaves its pool unfed;       *)
(* "perPoolFed" feeds only the pools launched on and leaves the pool of  *)
(* an exempt turn that did not launch there. No cell has a launch on c's *)
(* own pools (no feeder's own turn draws a pool, and the seat is no      *)
(* worker pool); the code (Ledger.fed) does not feed on them.            *)
Close(c) ==
    /\ turn[c] # "none"
    /\ unfed' = [unfed EXCEPT ![c] =
           IF Variant = "perPoolFed"
           THEN (@ \ launched[c])
                \cup (IF turn[c] \in WorkerPools
                         /\ turn[c] \notin launched[c]
                      THEN {turn[c]} ELSE {})
           ELSE IF launched[c] # {} THEN {}
           ELSE @ \cup (IF turn[c] \in WorkerPools THEN {turn[c]} ELSE {})]
    /\ turn' = [turn EXCEPT ![c] = "none"]
    /\ launched' = [launched EXCEPT ![c] = {}]
(* The drainer completes its turn (reservation-complete or -fail).       *)
End(c) == /\ alive[c] /\ Close(c)
          /\ UNCHANGED <<tick, used, queued, busy, room, alive>>
(* The drainer dies before it completes its turn, or its completion is   *)
(* lost.                                                                 *)
Die(c) == /\ turn[c] # "none" /\ alive[c]
          /\ alive' = [alive EXCEPT ![c] = FALSE]
          /\ UNCHANGED <<tick, used, queued, turn, launched, unfed, busy,
                         room>>
(* The ledger drops the turn of a drainer seen gone                      *)
(* (admission_reservations.py:release_dead); "noPrune" never does.       *)
Prune(c) == /\ ~alive[c] /\ Variant # "noPrune" /\ Close(c)
            /\ alive' = [alive EXCEPT ![c] = TRUE]
            /\ UNCHANGED <<tick, used, queued, busy, room>>
Finish(w) == /\ busy[w] /\ busy' = [busy EXCEPT ![w] = FALSE]
             /\ UNCHANGED <<tick, used, queued, turn, launched, unfed, room,
                            alive>>
(* A worker pool's meter or marks change: it gains or loses room.        *)
Meter(w) == /\ room' = [room EXCEPT ![w] = ~room[w]]
            /\ UNCHANGED <<tick, used, queued, turn, launched, unfed, busy,
                           alive>>
Next == \/ Tick
        \/ \E c \in Coordinators :
               Arrive(c) \/ Start(c) \/ End(c) \/ Die(c) \/ Prune(c)
        \/ \E c \in Coordinators, d \in Draws : Launch(c, d)
        \/ \E w \in WorkerPools : Finish(w) \/ Meter(w)
Spec == Init /\ [][Next]_vars /\ \A c \in Coordinators : WF_vars(Prune(c))

TypeOK == /\ tick \in 0..Ticks /\ used \in 0..(Target + Cost)
          /\ queued \in [Coordinators -> BOOLEAN]
          /\ turn \in [Coordinators ->
                       {"none", "line", "any"} \cup WorkerPools]
          /\ launched \in [Coordinators -> SUBSET WorkerPools]
          /\ unfed \in [Coordinators -> SUBSET WorkerPools]
          /\ busy \in [WorkerPools -> BOOLEAN]
          /\ room \in [WorkerPools -> BOOLEAN]
          /\ alive \in [Coordinators -> BOOLEAN]
(* (1) F1263: a dispatching turn under the ceiling is admitted, whatever *)
(* the pace line. Fails in "paced".                                      *)
DispatchAdmitted ==
    \A c \in Coordinators :
        Dispatching(c) /\ UnderCeiling(c) => ENABLED Start(c)
(* (2) Every other turn keeps the pace line. Fails in "anyTurn".         *)
OthersPaced ==
    \A c \in Coordinators :
        Waiting(c) /\ ~Dispatching(c) /\ ~UnderLine => ~ENABLED Start(c)
(* (3) The ceiling and the hold still apply: a turn is admitted only     *)
(* under the ceiling with the others' hold counted. Fails in             *)
(* "unbounded".                                                          *)
CeilingKept ==
    \A c \in Coordinators : Waiting(c) /\ ENABLED Start(c) => UnderCeiling(c)
(* (4) Main's bound (1): no two exempt turns are for pools a job draws   *)
(* together, one pool included. Fails in "sharedSlot" and "perPool".     *)
OneExemptPerIdleSlot ==
    \A c, d \in Coordinators :
        c # d /\ turn[c] \in WorkerPools /\ turn[d] \in WorkerPools
            => Covers(turn[c]) \cap Covers(turn[d]) = {}
(* (5) Main's bound (2), per coordinator (the F1264 outage): no exempt   *)
(* turn of c runs while an exempt turn of c fed nothing and no turn of c *)
(* launched since. Fails in "neverFeeds" and "perPoolFed".               *)
ExemptionFollowsDispatch ==
    \A c \in Coordinators : turn[c] \in WorkerPools => unfed[c] = {}
(* (6) A dead drainer's turn eventually holds no slot. Fails in          *)
(* "noPrune".                                                            *)
DeadTurnFreed ==
    \A c \in Coordinators :
        (turn[c] # "none" /\ ~alive[c]) ~> (turn[c] = "none")
(* (7) F1264: no exempt turn is for a pool a job on it could not draw.   *)
(* Fails in "routeBlind".                                                *)
ExemptOnlyDrawable ==
    \A c \in Coordinators :
        turn[c] \in WorkerPools => Covers(turn[c]) \cap Blocked = {}
(* (8) F1264: no exempt turn of c is for a pool drawn with one c's turn  *)
(* itself draws. Fails in "selfBlind".                                   *)
ExemptNotSelfDrawn ==
    \A c \in Coordinators :
        turn[c] \in WorkerPools => Covers(turn[c]) \cap Own(c) = {}
(* Witness, which known_bugs/admission_dispatch_pace_reach.cfg and       *)
(* admission_dispatch_pace_reach_draws.cfg expect violated: an exempt    *)
(* turn runs in "exempt" in the main and draws cells, so (1) to (5) are  *)
(* not vacuous there. (7) holds trivially where no pool is blocked, as   *)
(* in the main and selfdraw cells. (8) is checked for a pool c's own     *)
(* turn draws in the main cell, where c2's own turn draws w2 alone, and  *)
(* for a pool drawn with one in the selfdraw cell, where c2's own turn   *)
(* draws w2, which a job draws with w1; NoSelfDrawerExempt's witnesses   *)
(* show c2 exempt in each. "routeBlind" on the draws cell and            *)
(* "selfBlind" on the selfdraw cell show that (7) and (8) can fail.      *)
NoExemptTurn == \A c \in Coordinators : turn[c] \notin WorkerPools
(* Witness, which known_bugs/admission_dispatch_pace_reach_self.cfg (the *)
(* main cell) and admission_dispatch_pace_reach_selfdraw.cfg (the        *)
(* selfdraw cell) expect violated: SelfDrawer's turn is exempt, so (8)   *)
(* is not vacuous for it there, nor (1) to (5) in the selfdraw cell.     *)
NoSelfDrawerExempt == turn[SelfDrawer] \notin WorkerPools
=============================================================================
