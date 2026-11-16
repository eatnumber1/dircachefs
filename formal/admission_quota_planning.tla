\* SPDX-License-Identifier: MIT
------------------- MODULE admission_quota_planning -------------------
(* F971 (Main 453, 513, 514): quota planning. One perishable pool that  *)
(* resets at Horizon; a preferred job B, blocked by a model mark until  *)
(* BUntil (or until cleared, BEnds FALSE); LCount ready jobs of a lower *)
(* priority on the same pool. Planning holds B's cost from the others   *)
(* while B can still run before the reset, wakes B's coordinator at its *)
(* planned start (russ, 2026-11-15) and, on an idle pool a screen       *)
(* waits for, tells the screen's owner. An idle pool qualifies from      *)
(* FreeAt (a renewal or a landing) if it is free (a zero window:         *)
(* Yubaba, NVIDIA, Cloudflare); a perishable one (MiniMax's five-hour    *)
(* and week windows, Main 515) only from RampFrom, its last ramp before  *)
(* its reset. Time is the deferred sweep's: one Tick is one sweep.       *)
EXTENDS Naturals
CONSTANTS Horizon, Quota, BCost, BService, BEnds, BUntil, LCount, LCost,
          FreeAt, IdlePool, RampFrom, Classify, Plan, Wake, TellOn
VARIABLES t, used, b, launchedL, wrongRefusal, woken, wokeAt, open,
          screen, told, toldAt, tells
vars == <<t, used, b, launchedL, wrongRefusal, woken, wokeAt, open,
          screen, told, toldAt, tells>>
ASSUME /\ Horizon \in Nat /\ Quota \in Nat /\ BCost \in Nat
       /\ BService \in Nat /\ BEnds \in BOOLEAN /\ BUntil \in Nat
       /\ LCount \in Nat /\ LCost \in Nat /\ FreeAt \in Nat
       /\ IdlePool \in {"free", "perishable"} /\ RampFrom \in Nat
       /\ Classify \in {"kind", "all-free"}
       /\ Plan \in {"plan", "none", "hoard"}
       /\ Wake \in {"planned", "early"} /\ TellOn \in BOOLEAN
Max(x, y) == IF x > y THEN x ELSE y
(* B is known future demand: blocked, its mark names an end, and its    *)
(* service fits between then (or now) and the reset.                    *)
Needed == /\ b = "blocked" /\ BEnds
          /\ Max(t, BUntil) + BService <= Horizon
(* "plan" is F971; "none" is admission before it (the pool drains);     *)
(* "hoard" holds B's cost whether or not B can run before the reset.    *)
Held == CASE Plan = "plan" -> IF Needed THEN BCost ELSE 0
          [] Plan = "none" -> 0
          [] Plan = "hoard" -> IF b = "blocked" THEN BCost ELSE 0
PlannedStart == BUntil
WakeDue == /\ ~woken /\ Needed
           /\ (Wake = "early" \/ t >= PlannedStart)
(* "all-free" takes every idle pool for a free one (Main 515's error).  *)
Qualifies(x) == /\ x >= FreeAt
                /\ \/ IdlePool = "free" \/ Classify = "all-free"
                   \/ x >= RampFrom
Idle == open /\ screen = "waiting"
Init == /\ t = 0 /\ used = 0 /\ b = "blocked" /\ launchedL = 0
        /\ wrongRefusal = FALSE /\ woken = FALSE /\ wokeAt = 0
        /\ open = Qualifies(0) /\ screen = "waiting"
        /\ told = FALSE /\ toldAt = 0 /\ tells = 0
(* A sweep: time moves once the planned wakes due now have been sent.   *)
Tick == /\ t < Horizon /\ ~(Wake = "planned" /\ WakeDue)
        /\ t' = t + 1 /\ open' = (open \/ Qualifies(t + 1))
        /\ UNCHANGED <<used, b, launchedL, wrongRefusal, woken, wokeAt,
                       screen, told, toldAt, tells>>
LaunchL == /\ t < Horizon /\ launchedL < LCount
           /\ used + LCost + Held <= Quota
           /\ used' = used + LCost /\ launchedL' = launchedL + 1
           /\ UNCHANGED <<t, b, wrongRefusal, woken, wokeAt, open, screen,
                          told, toldAt, tells>>
(* A refusal that fits the pool while nothing that can still run before *)
(* the reset needs the room is waste (P1, conservation).                 *)
RefuseL == /\ t < Horizon /\ launchedL < LCount
           /\ used + LCost + Held > Quota
           /\ wrongRefusal' = (wrongRefusal \/
                  (used + LCost <= Quota /\ ~Needed))
           /\ UNCHANGED <<t, used, b, launchedL, woken, wokeAt, open,
                          screen, told, toldAt, tells>>
WakeB == /\ WakeDue
         /\ woken' = TRUE /\ wokeAt' = t
         /\ UNCHANGED <<t, used, b, launchedL, wrongRefusal, open, screen,
                        told, toldAt, tells>>
LaunchB == /\ b = "blocked" /\ woken /\ BEnds /\ t >= BUntil
           /\ t + BService <= Horizon /\ used + BCost <= Quota
           /\ b' = "launched" /\ used' = used + BCost
           /\ UNCHANGED <<t, launchedL, wrongRefusal, woken, wokeAt, open,
                          screen, told, toldAt, tells>>
TellOwner == /\ TellOn /\ Idle /\ ~told
             /\ told' = TRUE /\ toldAt' = t /\ tells' = tells + 1
             /\ UNCHANGED <<t, used, b, launchedL, wrongRefusal, woken,
                            wokeAt, open, screen>>
Restart == /\ told /\ screen = "waiting"
           /\ screen' = "running"
           /\ UNCHANGED <<t, used, b, launchedL, wrongRefusal, woken, wokeAt,
                          open, told, toldAt, tells>>
Next == Tick \/ LaunchL \/ RefuseL \/ WakeB \/ LaunchB \/ TellOwner
        \/ Restart
Spec == /\ Init /\ [][Next]_vars
        /\ WF_vars(Tick) /\ WF_vars(WakeB) /\ WF_vars(TellOwner)
        /\ WF_vars(Restart)
TypeOK == /\ t \in 0..Horizon /\ used \in Nat
          /\ b \in {"blocked", "launched"} /\ launchedL \in 0..LCount
          /\ wrongRefusal \in BOOLEAN /\ woken \in BOOLEAN
          /\ wokeAt \in 0..Horizon /\ open \in BOOLEAN
          /\ toldAt \in 0..Horizon
          /\ screen \in {"waiting", "running"} /\ told \in BOOLEAN
          /\ tells \in Nat
CeilingSafe == used <= Quota
(* Blocked preferred work whose block has ended in time still fits.     *)
PreferredFunded == (Needed /\ t >= BUntil) => used + BCost <= Quota
(* No fitting job is refused for room nothing can use before the reset. *)
Conserves == ~wrongRefusal
(* A coordinator with planned work is woken at its planned start, not   *)
(* before and not after, and it is woken.                               *)
WokenAtPlannedStart == woken => wokeAt = PlannedStart
PlannedWorkWoken == (BEnds /\ BUntil + BService <= Horizon) => <>woken
(* An idle pool while queued work could run on it is an event to       *)
(* that work's owner, once per episode, and the work runs.              *)
IdleReported == Idle ~> screen = "running"
OnePerEpisode == tells <= 1
(* A perishable pool is told idle only inside its ramp (Main 515).      *)
NoFalseIdle == (told /\ IdlePool = "perishable") => toldAt >= RampFrom
=======================================================================
