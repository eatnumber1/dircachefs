\* SPDX-License-Identifier: MIT
------------------------ MODULE admission_grant_pace ------------------------
(* F1152 (russ, 2026-11-20: "Spend promotional deliberately"): the pace   *)
(* line of a pool whose window is a grant, the promotional Anthropic API  *)
(* credit, over the turns of formal/admission_reservation_release.tla.    *)
(* The line runs from the reading at which the meter last moved           *)
(* (anchorTick, anchorUsed) to the target at the grant's expiry (tick =   *)
(* Ticks): tools/agents/admission.py:credit_pace_refusal. PaceGate picks  *)
(* the deciding turns the line exempts: "deciding", every one, as the     *)
(* design; "credit", the code's class gate (F1213). Either way the meter  *)
(* can stand above a line drawn from the window's start. Variant          *)
(* "rebased" is the design; "window" puts back the line from the window's *)
(* start, which held every api/ job until the line caught up (F1152);     *)
(* "unpaced" puts back the exemption that did not pace the credit at all. *)
(* docs/plan/notes/f1152-promo-credit.md.                                 *)
EXTENDS admission_reservation_release, Integers

CONSTANTS Target, Ticks, Deciding, Variant, ClassOne, Classless,
          Launches, PaceGate
ASSUME /\ Target \in Nat /\ Ticks \in Nat \ {0}
       /\ Deciding \subseteq Coordinators
       /\ Variant \in {"rebased", "window", "unpaced"}
       /\ ClassOne \subseteq Coordinators /\ Classless \subseteq Coordinators
       /\ ClassOne \cap Classless = {} /\ Launches \subseteq Coordinators
       /\ PaceGate \in {"deciding", "credit", "week", "classOneOnly"}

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
(* F1213: the deciding turns the line exempts. A coordinator's jobs are   *)
(* of class 1 (ClassOne), of no class, their checks naming no             *)
(* coordinator (Classless), or of class 2 or worse (the rest); launches   *)
(* (Launches) or turns. "credit" is the code's class gate on the credit,  *)
(* tools/agents/admission.py:claim_pace_exempt: class 1 or no class. Each *)
(* other gate but "deciding", the design's, puts back one mistake:        *)
(* "week" the week pools' gate on the credit                              *)
(* (admission.py:claim_week_pace_exempt), which also exempts a launch of  *)
(* any class; "classOneOnly" paces the no-class case.                     *)
PassesGate(c) ==
    CASE PaceGate = "deciding" -> TRUE
      [] PaceGate = "credit" -> c \in ClassOne \cup Classless
      [] PaceGate = "week" -> c \in ClassOne \cup Classless \cup Launches
      [] OTHER -> c \in ClassOne
Paced(c) == ~(c \in Deciding /\ PassesGate(c))
(* tools/agents/admission.py:budget_refusal under the target, and the     *)
(* pace line for a turn Paced names: one that is not deciding, or         *)
(* deciding and failing PassesGate.                                       *)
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
(* (1) The burn is paced: a paced turn, one that is not deciding or that  *)
(* the gate does not pass (Paced), is admitted only under the line from   *)
(* the last reading to the target by the expiry. Fails in "unpaced".      *)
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
(* (4) F1213: the class gate holds a claim of class 2 or worse, deciding  *)
(* or not, to the line from the last reading. Fails in "week".            *)
CreditClassHeld ==
    \A c \in Coordinators \ (ClassOne \cup Classless) :
        CanAdmit(c) => Counted + Cost <= RebasedLine
(* (5) F1213: a deciding claim of class 1 or of no class passes the line: *)
(* it is admitted when it fits under the target. Fails in                 *)
(* "classOneOnly".                                                        *)
CreditClassPasses ==
    \A c \in Deciding \cap (ClassOne \cup Classless) :
        (/\ Waiting(c) /\ Counted + Cost <= Ceiling
         /\ Counted + Cost <= Target)
        => Allowed(c)
=============================================================================
