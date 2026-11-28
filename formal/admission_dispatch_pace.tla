\* SPDX-License-Identifier: MIT
---------------------- MODULE admission_dispatch_pace -----------------------
(* F1263: the week pool's pace line beside the dependency hold           *)
(* (docs/rules/process/pace-claude-quota.md,                             *)
(* docs/rules/process/pace-week-pools-until-planning.md). One seat pool, *)
(* the Claude week, pays every coordinator's turns; a coordinator's turn *)
(* routes worker jobs to the pools of WorkerPools, and Feeders are the   *)
(* coordinators whose work routes there at all. The seat has a ceiling   *)
(* (Target, tools/agents/admission.py:budget_refusal and                 *)
(* _headroom_decision) and a pace line (Line, pace_refusal). Holder's    *)
(* chain holds Hold points of the seat for its dependent jobs            *)
(* (_chain_holds): every other turn counts them under the ceiling, and   *)
(* the holder may spend them.                                            *)
(*                                                                       *)
(* russ, 2026-11-28, chose "Exempt dispatching turns": a coordinator     *)
(* turn passes the pace line while one of its workers' pools sits idle   *)
(* with fit work queued, and the ceiling still applies. Main             *)
(* (2026-11-28, row F1263) bounded it so that it is not every turn: (1)  *)
(* an exempt turn takes, while it runs, the free slot of the idle pool   *)
(* it is exempt for; (2) a coordinator whose last exempt turn for a pool *)
(* launched nothing there is not exempt for that pool again until a turn *)
(* of it launches there. Its paced turns still run whenever the seat is  *)
(* under its line, so it is never shut out for good.                     *)
(*                                                                       *)
(* How admission knows it (admission.py:idle_worker_pools): the turn is  *)
(* a coordinator's (job_kind turn/*, its seat named by --session-state   *)
(* and --chain-from), and its queued messages are the fit work, since    *)
(* admission cannot read which worker job a message becomes. A worker    *)
(* pool is one some model_chains entry draws and the turn does not. It   *)
(* is free (Free) when no admitted job runs on it (busy), it has room (a *)
(* worker job there would pass its own ceiling and pace line, and a      *)
(* chained model of it is not marked) and no open exempt turn holds its  *)
(* slot. A launch names the turn that made it (DCFS_TURN_RESERVATION).   *)
(*                                                                       *)
(* Variant "exempt" is the design. The others each put back one mistake: *)
(* "paced", the code before F1263, refuses the dispatching turn while    *)
(* the worker pool idles and its quota perishes (Concierge, 2026-11-28   *)
(* 13:55 PST); "anyTurn" exempts every turn, so the seat is not paced;   *)
(* "unbounded" lets the exempt turn past the ceiling and the hold;       *)
(* "sharedSlot" lets two turns be exempt for one free slot; "neverFeeds" *)
(* keeps exempting a coordinator for a pool it never feeds.              *)
EXTENDS Integers, FiniteSets

CONSTANTS Coordinators, WorkerPools, Feeders, Holder, Hold, Target, Ticks,
          Cost, Variant
ASSUME /\ Feeders \subseteq Coordinators /\ Holder \in Coordinators
       /\ Hold \in Nat /\ Target \in Nat /\ Ticks \in Nat \ {0}
       /\ Cost \in Nat \ {0}
       /\ Variant \in {"exempt", "paced", "anyTurn", "unbounded",
                       "sharedSlot", "neverFeeds"}

(* turn[c]: "none", no turn of c runs; "line", one admitted under the    *)
(* line; "any", one "anyTurn" exempted for no pool; or the worker pool   *)
(* whose slot c's exempt turn holds. launched[c]: the pools c's running  *)
(* turn launched on. unfed[c]: the pools of c's exempt turns that        *)
(* launched nothing there, until a turn of c launches there.             *)
VARIABLES tick, used, queued, turn, launched, unfed, busy, room
vars == <<tick, used, queued, turn, launched, unfed, busy, room>>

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
(* Bound (1): an open exempt turn holds the free slot it is exempt for.  *)
Free(w) == /\ ~busy[w] /\ room[w]
           /\ Variant = "sharedSlot" \/ \A d \in Coordinators : turn[d] # w
(* Bound (2): not for a pool c's last exempt turn for it did not feed.   *)
Eligible(c, w) == /\ Free(w)
                  /\ Variant = "neverFeeds" \/ w \notin unfed[c]
Waiting(c) == queued[c] /\ turn[c] = "none"
Dispatching(c) == Waiting(c) /\ \E w \in WorkerPools : Eligible(c, w)

Init == /\ tick = 0 /\ used = 0
        /\ queued = [c \in Coordinators |-> FALSE]
        /\ turn = [c \in Coordinators |-> "none"]
        /\ launched = [c \in Coordinators |-> {}]
        /\ unfed = [c \in Coordinators |-> {}]
        /\ busy = [w \in WorkerPools |-> FALSE]
        /\ room \in [WorkerPools -> BOOLEAN]
Tick == /\ tick < Ticks /\ tick' = tick + 1
        /\ UNCHANGED <<used, queued, turn, launched, unfed, busy, room>>
(* A message reaches c's inbox about the work it has.                    *)
Arrive(c) == /\ ~queued[c] /\ queued' = [queued EXCEPT ![c] = TRUE]
             /\ UNCHANGED <<tick, used, turn, launched, unfed, busy, room>>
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
    /\ UNCHANGED <<tick, launched, unfed, busy, room>>
(* c's running turn launches a worker job on a pool its work routes to,  *)
(* which admits it there.                                                *)
Launch(c, w) ==
    /\ turn[c] # "none" /\ w \in Feeds(c) /\ ~busy[w] /\ room[w]
    /\ busy' = [busy EXCEPT ![w] = TRUE]
    /\ launched' = [launched EXCEPT ![c] = @ \cup {w}]
    /\ UNCHANGED <<tick, used, queued, turn, unfed, room>>
(* c's turn ends: an exempt turn that launched nothing on its pool       *)
(* leaves it unfed, and a launch on a pool feeds it.                     *)
End(c) ==
    /\ turn[c] # "none"
    /\ unfed' = [unfed EXCEPT ![c] =
           (@ \ launched[c])
           \cup (IF turn[c] \in WorkerPools /\ turn[c] \notin launched[c]
                 THEN {turn[c]} ELSE {})]
    /\ turn' = [turn EXCEPT ![c] = "none"]
    /\ launched' = [launched EXCEPT ![c] = {}]
    /\ UNCHANGED <<tick, used, queued, busy, room>>
Finish(w) == /\ busy[w] /\ busy' = [busy EXCEPT ![w] = FALSE]
             /\ UNCHANGED <<tick, used, queued, turn, launched, unfed, room>>
(* A worker pool's meter or marks change: it gains or loses room.        *)
Meter(w) == /\ room' = [room EXCEPT ![w] = ~room[w]]
            /\ UNCHANGED <<tick, used, queued, turn, launched, unfed, busy>>
Next == \/ Tick
        \/ \E c \in Coordinators : Arrive(c) \/ Start(c) \/ End(c)
        \/ \E c \in Coordinators, w \in WorkerPools : Launch(c, w)
        \/ \E w \in WorkerPools : Finish(w) \/ Meter(w)
Spec == Init /\ [][Next]_vars

TypeOK == /\ tick \in 0..Ticks /\ used \in 0..(Target + Cost)
          /\ queued \in [Coordinators -> BOOLEAN]
          /\ turn \in [Coordinators ->
                       {"none", "line", "any"} \cup WorkerPools]
          /\ launched \in [Coordinators -> SUBSET WorkerPools]
          /\ unfed \in [Coordinators -> SUBSET WorkerPools]
          /\ busy \in [WorkerPools -> BOOLEAN]
          /\ room \in [WorkerPools -> BOOLEAN]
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
(* (4) Main's bound (1): at most one exempt turn holds a pool's free     *)
(* slot. Fails in "sharedSlot".                                          *)
OneExemptPerIdleSlot ==
    \A w \in WorkerPools : Cardinality({c \in Coordinators : turn[c] = w}) <= 1
(* (5) Main's bound (2): an exempt turn is never for a pool its          *)
(* coordinator's last exempt turn for it did not feed, unless a turn of  *)
(* it launched there since. Fails in "neverFeeds".                       *)
ExemptionFollowsDispatch ==
    \A c \in Coordinators : turn[c] \in WorkerPools => turn[c] \notin unfed[c]
(* Witness, which known_bugs/admission_dispatch_pace_reach.cfg expects   *)
(* violated: an exempt turn runs in "exempt", so (1) to (5) are not      *)
(* vacuous.                                                              *)
NoExemptTurn == \A c \in Coordinators : turn[c] \notin WorkerPools
=============================================================================
