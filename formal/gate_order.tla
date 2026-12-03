\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE gate_order ------------------------------
(***************************************************************************)
(* Who bazel_gate.py admits next (tools/agents/gate_queue.py, `turn`).     *)
(* The problem, the design and the mapping to the code are in              *)
(* tools/agents/README.md, "The queue in front of admission", and          *)
(* formal/README-gate-order.md.                                            *)
(*                                                                         *)
(* A non-land claim takes a ticket (nlq, in arrival order) and PASSES the  *)
(* lands-waiting file only as the head of nlq and while the land does not  *)
(* wait; the land passes at once. The claims that passed race for          *)
(* admission (Acquire: any of them, flock orders no waiters). The holder   *)
(* of admission takes units as they are released and runs when it has its  *)
(* weight (Admit), which also ends its ticket. Units are modeled by count; *)
(* formal/gate.tla models the flocks.                                      *)
(*                                                                         *)
(* Checked: LandAhead (no non-land passes while the land waits), OneAhead  *)
(* (at most one non-land has passed and not been admitted: the claim the   *)
(* land may have to wait for), LandRuns (the land runs, though the small   *)
(* claims come back for ever) and OtherRuns (they run too: the land comes  *)
(* once). Bug "unordered" is the wake-up order (any waiter passes):        *)
(* LandRuns fails. Bug "fifoOnly" has no land priority (the head passes    *)
(* though the land waits): LandAhead fails. Every step is weakly fair.     *)
(*                                                                         *)
(* Lands ahead of every other claim is Main's order (land throughput       *)
(* first, 2026-11-06), so the other claims are not starvation-free: with   *)
(* Returning, the land comes back each time, and OtherRuns fails (the      *)
(* known limitation, known_bugs/gate_order_returning_land.cfg). The        *)
(* witness is one land that returns; in practice the cost is overlapping   *)
(* lands of several lanes (the next land holds lands-waiting while the     *)
(* last one waits or runs), which one Land constant cannot express.        *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Clients,    \* the claims that come back for ever, and the land
    Land,       \* the land: it arrives once, or again if Returning
    Weight,     \* Weight[c]: the units c needs, at most Units
    Units,      \* the units the gate has
    Bug,        \* "none", "unordered" or "fifoOnly"
    Returning   \* whether the land comes back after it has run

ASSUME Land \in Clients
ASSUME \A c \in Clients : Weight[c] \in 1..Units
ASSUME Bug \in {"none", "unordered", "fifoOnly"}
ASSUME Returning \in BOOLEAN

VARIABLES
    st,         \* st[c]: "idle", "wait" (arrived, not yet admitted), "run"
    nlq,        \* the tickets of the non-land claims, in arrival order
    cont,       \* the claims that passed lands-waiting and race for admission
    adm,        \* the claim that holds admission, or "none"
    held,       \* held[c]: the units c holds
    arrived,    \* whether the land has arrived
    late        \* whether a non-land passed while the land waited

vars == <<st, nlq, cont, adm, held, arrived, late>>

Elems(s) == {s[i] : i \in 1..Len(s)}

RECURSIVE SumHeld(_)
SumHeld(S) == IF S = {} THEN 0
              ELSE LET c == CHOOSE x \in S : TRUE
                   IN held[c] + SumHeld(S \ {c})

Free == Units - SumHeld(Clients)

LandWaits == arrived /\ st[Land] = "wait"

Init ==
    /\ st = [c \in Clients |-> "idle"]
    /\ nlq = <<>>
    /\ cont = {}
    /\ adm = "none"
    /\ held = [c \in Clients |-> 0]
    /\ arrived = FALSE
    /\ late = FALSE

(* A claim arrives; a non-land takes a ticket. *)
Arrive(c) ==
    /\ st[c] = "idle"
    /\ (c = Land => (Returning \/ ~arrived))
    /\ st' = [st EXCEPT ![c] = "wait"]
    /\ nlq' = IF c = Land THEN nlq ELSE Append(nlq, c)
    /\ arrived' = (arrived \/ c = Land)
    /\ UNCHANGED <<cont, adm, held, late>>

(* A claim passes lands-waiting. *)
Pass(c) ==
    /\ st[c] = "wait"
    /\ c \notin cont
    /\ adm # c
    /\ CASE c = Land -> TRUE
          [] Bug = "unordered" -> c \in Elems(nlq)
          [] Bug = "fifoOnly" -> c = nlq[1]
          [] OTHER -> c = nlq[1] /\ ~LandWaits
    /\ cont' = cont \cup {c}
    /\ late' = (late \/ (c # Land /\ LandWaits))
    /\ UNCHANGED <<st, nlq, adm, held, arrived>>

(* One of the claims that passed calls for admission and gets it: the race. *)
Acquire(c) ==
    /\ adm = "none"
    /\ c \in cont
    /\ adm' = c
    /\ cont' = cont \ {c}
    /\ UNCHANGED <<st, nlq, held, arrived, late>>

(* The holder takes a unit as one is free, and keeps it. *)
Take(c) ==
    /\ adm = c
    /\ held[c] < Weight[c]
    /\ Free > 0
    /\ held' = [held EXCEPT ![c] = @ + 1]
    /\ UNCHANGED <<st, nlq, cont, adm, arrived, late>>

(* It has its weight: it runs, admission passes and its ticket ends. *)
Admit(c) ==
    /\ adm = c
    /\ held[c] = Weight[c]
    /\ st' = [st EXCEPT ![c] = "run"]
    /\ adm' = "none"
    /\ nlq' = SelectSeq(nlq, LAMBDA x: x # c)
    /\ UNCHANGED <<cont, held, arrived, late>>

(* The run ends and its units are released. *)
Finish(c) ==
    /\ st[c] = "run"
    /\ st' = [st EXCEPT ![c] = "idle"]
    /\ held' = [held EXCEPT ![c] = 0]
    /\ UNCHANGED <<nlq, cont, adm, arrived, late>>

Next == \E c \in Clients :
    Arrive(c) \/ Pass(c) \/ Acquire(c) \/ Take(c) \/ Admit(c) \/ Finish(c)

Spec == Init /\ [][Next]_vars

FairSpec ==
    /\ Spec
    /\ \A c \in Clients :
        /\ WF_vars(Arrive(c))
        /\ WF_vars(Pass(c))
        /\ WF_vars(Acquire(c))
        /\ WF_vars(Take(c))
        /\ WF_vars(Admit(c))
        /\ WF_vars(Finish(c))

TypeOK ==
    /\ st \in [Clients -> {"idle", "wait", "run"}]
    /\ nlq \in Seq(Clients)
    /\ cont \subseteq Clients
    /\ adm \in Clients \cup {"none"}
    /\ held \in [Clients -> 0..Units]
    /\ arrived \in BOOLEAN
    /\ late \in BOOLEAN

UnitsOK == Free \in 0..Units

LandAhead == ~late

OneAhead ==
    Cardinality(({c \in cont : c # Land} \cup
                 (IF adm \in Clients /\ adm # Land THEN {adm} ELSE {}))) <= 1

LandRuns == (st[Land] = "wait") ~> (st[Land] = "run")

OtherRuns == \A c \in Clients \ {Land} : (st[c] = "wait") ~> (st[c] = "run")
=============================================================================
