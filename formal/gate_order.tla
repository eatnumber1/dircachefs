\* SPDX-License-Identifier: MIT
------------------------------ MODULE gate_order ------------------------------
(***************************************************************************)
(* Who bazel_gate.py admits next (tools/agents/bazel_gate.py, `reserve`;   *)
(* F-row for the starvation-free gate, Main 2026-11-06).                   *)
(*                                                                         *)
(* THE PROBLEM. A claim that does not fit holds `admission` (an flock) and *)
(* takes units as they are released; the next claim is whichever waiter    *)
(* wins the wake-up of that flock, which flock(2) does not order. A full   *)
(* claim (a land's presubmit, weight 4 of 4) waits behind the claims that  *)
(* win the race, and small runs that arrive again and again can win it for *)
(* ever: on 2026-11-06 Liskov's S2 presubmit waited two hours behind 19    *)
(* gate processes and nothing landed for three.                            *)
(*                                                                         *)
(* THE DESIGN the model stands for. Admission is a queue, not a race: a    *)
(* claim joins it in arrival order, and the next to hold admission is the  *)
(* first LAND in the queue, else the first claim (a land announces itself *)
(* in a file that the others must pass first; the file is the mechanism,  *)
(* the model keeps only its effect). The holder of admission takes units  *)
(* as they are released and keeps them until it has its weight (as `reserve`*)
(* does today), then runs and releases admission. The units themselves    *)
(* are modeled by their count: formal/gate.tla models the flocks.        *)
(*                                                                         *)
(* WHAT IS CHECKED. LandRuns: a land that has joined the queue runs, though*)
(* the small claims come back for ever (weak fairness of every step but   *)
(* the choice of the next holder, which is the thing under test). OtherRuns*)
(* : a small claim runs too, since a land arrives once (lands ahead of   *)
(* everything is a priority, so a stream of lands would starve the rest: *)
(* README-gate-order.md says so). LandAhead: a claim that is not a land is *)
(* never chosen while a land waits. Bug "unordered" is today's race: the  *)
(* next holder is any waiter, and LandRuns and OtherRuns fail. Bug        *)
(* "fifoOnly" is the queue without the land's priority: LandAhead fails.  *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Clients,    \* the claims that come back for ever, and the land
    Land,       \* the one land: it joins the queue once
    Weight,     \* Weight[c]: the units c needs, at most Units
    Units,      \* the units the gate has
    Bug         \* "none", "unordered" or "fifoOnly"

ASSUME Land \in Clients
ASSUME \A c \in Clients : Weight[c] \in 1..Units
ASSUME Bug \in {"none", "unordered", "fifoOnly"}

VARIABLES
    st,         \* st[c]: "idle", "wait" (in the queue or holding admission),
                \* "run"
    queue,      \* the claims waiting for admission, in arrival order
    adm,        \* the claim that holds admission, or "none"
    held,       \* held[c]: the units c holds
    arrived,    \* whether the land has joined the queue
    overtook    \* whether a claim that is not a land was chosen while the land
                \* waited

vars == <<st, queue, adm, held, arrived, overtook>>

Elems(s) == {s[i] : i \in 1..Len(s)}

RECURSIVE SumHeld(_)
SumHeld(S) == IF S = {} THEN 0
              ELSE LET c == CHOOSE x \in S : TRUE
                   IN held[c] + SumHeld(S \ {c})

Free == Units - SumHeld(Clients)

Init ==
    /\ st = [c \in Clients |-> "idle"]
    /\ queue = <<>>
    /\ adm = "none"
    /\ held = [c \in Clients |-> 0]
    /\ arrived = FALSE
    /\ overtook = FALSE

(* A claim joins the queue; the land joins once. *)
Arrive(c) ==
    /\ st[c] = "idle"
    /\ (c = Land => ~arrived)
    /\ st' = [st EXCEPT ![c] = "wait"]
    /\ queue' = Append(queue, c)
    /\ arrived' = (arrived \/ c = Land)
    /\ UNCHANGED <<adm, held, overtook>>

(* Who may hold admission next. *)
Next0(c) ==
    CASE Bug = "unordered" -> c \in Elems(queue)
      [] Bug = "fifoOnly" -> c = queue[1]
      [] OTHER -> IF Land \in Elems(queue) THEN c = Land ELSE c = queue[1]

Choose(c) ==
    /\ adm = "none"
    /\ queue # <<>>
    /\ c \in Elems(queue)
    /\ Next0(c)
    /\ adm' = c
    /\ queue' = SelectSeq(queue, LAMBDA x: x # c)
    /\ overtook' = (overtook \/ (c # Land /\ Land \in Elems(queue)))
    /\ UNCHANGED <<st, held, arrived>>

(* The holder takes a unit as one is free, and keeps it. *)
Take(c) ==
    /\ adm = c
    /\ held[c] < Weight[c]
    /\ Free > 0
    /\ held' = [held EXCEPT ![c] = @ + 1]
    /\ UNCHANGED <<st, queue, adm, arrived, overtook>>

(* It has its weight: it runs and admission passes. *)
Admit(c) ==
    /\ adm = c
    /\ held[c] = Weight[c]
    /\ st' = [st EXCEPT ![c] = "run"]
    /\ adm' = "none"
    /\ UNCHANGED <<queue, held, arrived, overtook>>

(* The run ends and its units are released. *)
Finish(c) ==
    /\ st[c] = "run"
    /\ st' = [st EXCEPT ![c] = "idle"]
    /\ held' = [held EXCEPT ![c] = 0]
    /\ UNCHANGED <<queue, adm, arrived, overtook>>

Next == \E c \in Clients :
    Arrive(c) \/ Choose(c) \/ Take(c) \/ Admit(c) \/ Finish(c)

(* No fairness for Choose in Spec; FairSpec gives it to the choice that the *)
(* design makes, and none to a race. *)
Spec == Init /\ [][Next]_vars

FairSpec ==
    /\ Spec
    /\ \A c \in Clients :
        /\ WF_vars(Arrive(c))
        /\ WF_vars(Take(c))
        /\ WF_vars(Admit(c))
        /\ WF_vars(Finish(c))
        /\ WF_vars(Choose(c))

TypeOK ==
    /\ st \in [Clients -> {"idle", "wait", "run"}]
    /\ queue \in Seq(Clients)
    /\ adm \in Clients \cup {"none"}
    /\ held \in [Clients -> 0..Units]
    /\ arrived \in BOOLEAN
    /\ overtook \in BOOLEAN

UnitsOK == Free \in 0..Units

LandAhead == ~overtook

LandRuns == (st[Land] = "wait") ~> (st[Land] = "run")

OtherRuns == \A c \in Clients \ {Land} : (st[c] = "wait") ~> (st[c] = "run")
=============================================================================
