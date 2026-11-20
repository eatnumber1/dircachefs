\* SPDX-License-Identifier: MIT
------------------------ MODULE admission_grant_pace ------------------------
(* F1152 (russ, 2026-11-20: "Spend promotional deliberately"): the pace   *)
(* line of a pool whose window is a grant, the promotional Anthropic API  *)
(* credit, over the turns of formal/admission_reservation_release.tla.    *)
(* The line runs from the reading at which the meter last moved           *)
(* (anchorTick, anchorUsed) to the target at the grant's expiry (tick =   *)
(* Ticks): tools/agents/admission.py:credit_pace_refusal. The model       *)
(* exempts every deciding turn from the line, the code only a deciding    *)
(* review of class 1 or of no class (admission.py:pace_exempt;            *)
(* README-admission-grant-pace.md, Gaps); either way the meter can stand  *)
(* above a line drawn from the window's start. Variant "rebased" is the   *)
(* design; "window" puts back the line from the window's start, which     *)
(* held every api/ job until the line caught up (F1152); "unpaced" puts   *)
(* back the exemption that did not pace the credit at all.                *)
(* docs/plan/notes/f1152-promo-credit.md.                                 *)
EXTENDS admission_reservation_release, Integers

CONSTANTS Target, Ticks, Deciding, Variant
ASSUME /\ Target \in Nat /\ Ticks \in Nat \ {0}
       /\ Deciding \subseteq Coordinators
       /\ Variant \in {"rebased", "window", "unpaced"}

VARIABLES tick, anchorTick, anchorUsed
gvars == <<tick, anchorTick, anchorUsed>>
allVars == <<phase, done, spent, meter, held, ended, aged,
             tick, anchorTick, anchorUsed>>

(* tools/agents/admission.py:credit_line: the remainder from the anchor   *)
(* reading to the target, by the share of the time from the anchor to    *)
(* the expiry gone. A meter that moved at the expiry has the target.      *)
RebasedLine ==
    IF anchorTick >= Ticks THEN Target
    ELSE anchorUsed + ((Target - anchorUsed) * (tick - anchorTick))
                      \div (Ticks - anchorTick)
(* tools/agents/admission.py:pace_line, the target by the share of the    *)
(* window gone.                                                           *)
WindowLine == (Target * tick) \div Ticks
Line == CASE Variant = "rebased" -> RebasedLine
          [] Variant = "window" -> WindowLine
          [] OTHER -> Target
Paced(c) == c \notin Deciding
(* tools/agents/admission.py:budget_refusal under the target, and the     *)
(* pace line for a turn that is not deciding.                             *)
Allowed(c) == /\ Counted + Cost <= Target
              /\ Paced(c) => Counted + Cost <= Line

GInit == Init /\ tick = 0 /\ anchorTick = 0 /\ anchorUsed = 0
GRequest(c) == Request(c) /\ UNCHANGED gvars
Admit(c) == Reserve(c) /\ Allowed(c) /\ UNCHANGED gvars
(* A reading. The anchor is the first reading at the meter's current     *)
(* level (tools/agents/admission.py:credit_anchor): it moves only when    *)
(* the reading does.                                                      *)
GRead ==
    /\ ReadMeter
    /\ tick' = tick
    /\ IF meter' # meter
       THEN anchorTick' = tick /\ anchorUsed' = meter'
       ELSE UNCHANGED <<anchorTick, anchorUsed>>
Tick ==
    /\ tick < Ticks /\ tick' = tick + 1
    /\ UNCHANGED <<phase, done, spent, meter, held, ended, aged,
                   anchorTick, anchorUsed>>
GComplete(c) == Complete(c) /\ UNCHANGED gvars
GAge(t) == Age(t) /\ UNCHANGED gvars
GNext == \/ GRead \/ Tick
         \/ \E c \in Coordinators : GRequest(c) \/ Admit(c) \/ GComplete(c)
         \/ \E t \in Turns : GAge(t)
GSpec == /\ GInit /\ [][GNext]_allVars
         /\ WF_allVars(GRead) /\ WF_allVars(Tick)
         /\ \A c \in Coordinators : /\ WF_allVars(GComplete(c))
                                    /\ SF_allVars(Admit(c))
         /\ \A t \in Turns : WF_allVars(GAge(t))

GTypeOK == /\ TypeOK
           /\ tick \in 0..Ticks /\ anchorTick \in 0..tick
           /\ anchorUsed \in 0..meter
Waiting(c) == c \notin Paused /\ phase[c] = "waiting" /\ done[c] < MaxTurns
CanAdmit(c) == Waiting(c) /\ Counted + Cost <= Ceiling /\ Allowed(c)
(* (1) The burn is paced: a turn that is not deciding is admitted only    *)
(* under the line from the last reading to the target by the expiry.      *)
(* Fails in "unpaced".                                                    *)
GrantPaced ==
    \A c \in Coordinators :
        CanAdmit(c) /\ Paced(c) => Counted + Cost <= RebasedLine
(* (2) F1152: a pool above a line drawn from the window's start is not    *)
(* held off until that line catches up: a turn that fits under the        *)
(* target and the line from the last reading is admitted. Fails in        *)
(* "window".                                                              *)
NotHeldByWindowLine ==
    \A c \in Coordinators :
        (/\ Waiting(c) /\ Counted + Cost <= Ceiling
         /\ Counted + Cost <= Target /\ Counted + Cost <= RebasedLine)
        => Allowed(c)
(* (3) Nothing starves: by the expiry the line is the target, so a        *)
(* waiting turn is admitted unless the spend leaves it no room under the  *)
(* target.                                                                *)
GrantTurnAdmitted ==
    \A c \in Coordinators \ Paused :
        phase[c] = "waiting" ~> (phase[c] # "waiting" \/ spent + Cost > Target)
=============================================================================
