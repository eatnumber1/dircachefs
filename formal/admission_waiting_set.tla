\* SPDX-License-Identifier: MIT
---------------------- MODULE admission_waiting_set ----------------------
(* Admission owns the waiting set. A refused job (a                       *)
(* launch, a coordinator's turn or a screen) waits as an entry of the     *)
(* set, not as a relaunch record. On an event (a request, a run's end, a  *)
(* reading, a failed start, a cancel; never a timer) Decide walks the set *)
(* in one transaction, by class then arrival, and reserves each entry     *)
(* that formal/admission_combined.tla:Allowed admits on every pool it     *)
(* charges, counting the reservations the walk has made. A refused entry  *)
(* blocks the later entries on its pools, unless the spend alone refuses  *)
(* it (Hopeless): no release in the window can make it fit. Variant       *)
(* "design" is that; each other puts one mistake back. The design, the    *)
(* cells and the results: docs/plan/notes/f1100-waiting-set.md.           *)
EXTENDS Naturals, FiniteSets, Sequences
CONSTANTS Entries, Pools, Owner, Kind, OwnerClass, ClaimOf, PoolsOf,
          CostOf, SpendOf, CapOf, TargetOf, ConcOf, ChainedOf, SetVariant
VARIABLES status, arr, seq, meter, pending, todo, blk
vars == <<status, arr, seq, meter, pending, todo, blk>>
Range(f) == {f[x] : x \in DOMAIN f}
ASSUME /\ IsFiniteSet(Entries) /\ IsFiniteSet(Pools)
       /\ Kind \in [Entries -> {"launch", "turn", "screen"}]
       /\ OwnerClass \in [Range(Owner) -> 1..3]
       /\ ClaimOf \in [Entries -> {"none", "deciding", "duty", "outage"}]
       /\ PoolsOf \in [Entries -> (SUBSET Pools) \ {{}}]
       /\ CostOf \in [Entries -> Nat] /\ SpendOf \in [Entries -> Nat]
       /\ \A e \in Entries : SpendOf[e] <= CostOf[e]
       /\ CapOf \in [Pools -> Nat] /\ TargetOf \in [Pools -> Nat]
       /\ ConcOf \in [Pools -> Nat] /\ ChainedOf \in [Pools -> BOOLEAN]
       /\ SetVariant \in {"design", "skip", "global", "startBeforeReserve",
                          "ownLaunchFirst", "hopelessBlocks"}
Class(e) == OwnerClass[Owner[e]]
RECURSIVE SumOver(_)
SumOver(S) == IF S = {} THEN 0
              ELSE LET x == CHOOSE x \in S : TRUE
                   IN CostOf[x] + SumOver(S \ {x})
Max(a, b) == IF a >= b THEN a ELSE b

(* An entry's life: "absent" (not yet asked), "waiting" (in the set),     *)
(* "reserved" (admitted and charged, not yet started), "running",         *)
(* "ended" (its charge held until a reading counts its spend), "done"     *)
(* (released: read, failed to start or cancelled). "admitted" is only     *)
(* startBeforeReserve's: decided but not charged until it starts.         *)
Statuses == {"absent", "waiting", "admitted", "reserved", "running",
             "ended", "done"}
(* What occupies a slot, and what holds a charge, in a status map st.     *)
Slot(st, p) == {x \in Entries : st[x] \in {"reserved", "running"}
                                /\ p \in PoolsOf[x]}
Held(st, p) == {x \in Entries : st[x] \in {"reserved", "running", "ended"}
                                /\ p \in PoolsOf[x]}
(* The combined model's predicate on pool p, for entry e, over status     *)
(* map st: its meter is this pool's reading plus every held charge (the   *)
(* reservations of this walk included), its running set the entries with *)
(* a slot. Time, the chain holds and planning's preferred work are fixed  *)
(* at nothing: the combined model checks those terms; this one checks     *)
(* the order of the set.                                                  *)
P(p, e, st) == INSTANCE admission_combined WITH
    Coordinators <- Entries, Paused <- {}, MaxTurns <- 1,
    Cost <- CostOf[e], Spend <- 0, Ceiling <- CapOf[p] + TargetOf[p] + 1,
    Release <- "lag", HoldPaused <- FALSE,
    Duty <- {x \in Entries : ClaimOf[x] = "duty"},
    OutageRow <- {x \in Entries : ClaimOf[x] = "outage"},
    Cap <- CapOf[p], Target <- TargetOf[p], PoolReserve <- 0,
    RampTarget <- TargetOf[p], Ticks <- 1, RampTicks <- 0,
    PacingOn <- FALSE, Chained <- ChainedOf[p], Conc <- ConcOf[p],
    MaxHold <- 0, OutageOpen <- TRUE, Variant <- "f1030",
    phase <- [x \in Entries |-> IF x \in Slot(st, p) THEN "running"
                                ELSE "idle"],
    done <- [x \in Entries |-> 0], spent <- 0,
    meter <- meter[p] + SumOver(Held(st, p)),
    held <- {}, ended <- {}, aged <- {},
    tick <- 0, claim <- ClaimOf, chainHold <- 0, planned <- 0,
    readSince <- [x \in Entries |-> FALSE]
(* x ranges over Entries so that the instance's constant Cost is          *)
(* substituted by a constant-level expression.                            *)
AllowedIn(e, st) ==
    \A x \in Entries : x = e => \A p \in PoolsOf[x] : P(p, x, st)!Allowed(x)
(* Refused on the spend alone, with nothing reserved or running: no       *)
(* release in this window lets it in.                                     *)
Hopeless(e) == ~AllowedIn(e, [x \in Entries |-> "done"])

(* The order of the set over arrivals a: class, then arrival.             *)
(* ownLaunchFirst ranks a launch before a turn of its class.              *)
Tier(e) == IF SetVariant = "ownLaunchFirst" /\ Kind[e] = "turn" THEN 1
           ELSE 0
Before(x, y, a) ==
    \/ Class(x) < Class(y)
    \/ Class(x) = Class(y) /\ Tier(x) < Tier(y)
    \/ Class(x) = Class(y) /\ Tier(x) = Tier(y) /\ a[x] < a[y]
(* The design's order, which the properties judge by.                     *)
Earlier(x, y, a) == \/ Class(x) < Class(y)
                    \/ Class(x) = Class(y) /\ a[x] < a[y]
RECURSIVE Sorted(_, _)
Sorted(S, a) ==
    IF S = {} THEN <<>>
    ELSE LET m == CHOOSE m \in S : \A y \in S \ {m} : Before(m, y, a)
         IN <<m>> \o Sorted(S \ {m}, a)
Share(x, y) == PoolsOf[x] \cap PoolsOf[y] # {}

(* The pools a refused entry blocks for the rest of the walk.             *)
Blocks(e) ==
    CASE SetVariant = "skip" -> {}
      [] SetVariant = "global" -> Pools
      [] SetVariant = "hopelessBlocks" -> PoolsOf[e]
      [] OTHER -> IF Hopeless(e) THEN {} ELSE PoolsOf[e]
Admits == IF SetVariant = "startBeforeReserve" THEN "admitted"
          ELSE "reserved"
Order(st, a) == Sorted({x \in Entries : st[x] = "waiting"}, a)
(* Decide is one ledger transaction. The model takes it as one entry per  *)
(* step (WalkStep, while todo is not empty) and lets no other action in   *)
(* until the walk ends, which is the same as one atomic step and keeps    *)
(* TLC from evaluating the whole walk as one nested expression.           *)
Walking == todo # <<>>

Init == /\ status = [e \in Entries |-> "absent"]
        /\ arr = [e \in Entries |-> 0] /\ seq = 1
        /\ meter = [p \in Pools |-> 0] /\ pending = FALSE
        /\ todo = <<>> /\ blk = {}
(* A request: admission's check and the refusal's record are one ledger   *)
(* transaction, so a request joins the set and the set is decided in the  *)
(* same transaction.                                                      *)
Request(e) ==
    /\ ~Walking /\ status[e] = "absent"
    /\ arr' = [arr EXCEPT ![e] = seq] /\ seq' = seq + 1
    /\ status' = [status EXCEPT ![e] = "waiting"]
    /\ todo' = Order(status', arr') /\ blk' = {}
    /\ pending' = FALSE
    /\ UNCHANGED meter
(* The event-driven decision over the whole set.                          *)
Decide ==
    /\ ~Walking /\ pending
    /\ todo' = Order(status, arr) /\ blk' = {}
    /\ pending' = FALSE
    /\ UNCHANGED <<status, arr, seq, meter>>
(* The walk's next entry: reserved when it is unblocked and allowed,      *)
(* counting this walk's reservations; else it blocks its pools.           *)
WalkStep ==
    /\ Walking
    /\ LET e == Head(todo)
           ok == PoolsOf[e] \cap blk = {} /\ AllowedIn(e, status)
       IN /\ status' = IF ok THEN [status EXCEPT ![e] = Admits] ELSE status
          /\ blk' = IF Tail(todo) = <<>> THEN {}
                    ELSE IF ok THEN blk ELSE blk \cup Blocks(e)
    /\ todo' = Tail(todo)
    /\ UNCHANGED <<arr, seq, meter, pending>>
(* The starter runs an admitted entry. Its charge is already held.        *)
Start(e) ==
    /\ ~Walking /\ status[e] \in {"reserved", "admitted"}
    /\ status' = [status EXCEPT ![e] = "running"]
    /\ UNCHANGED <<arr, seq, meter, pending, todo, blk>>
(* A start that fails or crashes releases the charge: an event.           *)
Fail(e) ==
    /\ ~Walking /\ status[e] \in {"reserved", "admitted"}
    /\ status' = [status EXCEPT ![e] = "done"]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, seq, meter, todo, blk>>
(* A run's end frees its slot (an event); its charge is held until a      *)
(* reading counts its spend, as formal/admission_reservation_release.tla  *)
(* releases on a reading after the lag.                                   *)
End(e) ==
    /\ ~Walking /\ status[e] = "running"
    /\ status' = [status EXCEPT ![e] = "ended"]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, seq, meter, todo, blk>>
RECURSIVE SpendSum(_)
SpendSum(S) == IF S = {} THEN 0
               ELSE LET x == CHOOSE x \in S : TRUE
                    IN SpendOf[x] + SpendSum(S \ {x})
SumOverSpend(p) ==
    SpendSum({x \in Entries : status[x] = "ended" /\ p \in PoolsOf[x]})
(* A reading counts the ended runs' spend and releases their charges.     *)
Read ==
    /\ ~Walking /\ \E x \in Entries : status[x] = "ended"
    /\ meter' = [p \in Pools |-> meter[p] + SumOverSpend(p)]
    /\ status' = [x \in Entries |-> IF status[x] = "ended" THEN "done"
                                    ELSE status[x]]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, seq, todo, blk>>
Cancel(e) ==
    /\ ~Walking /\ status[e] = "waiting"
    /\ status' = [status EXCEPT ![e] = "done"]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, seq, meter, todo, blk>>
Next == \/ Decide \/ WalkStep \/ Read
        \/ \E e \in Entries : \/ Request(e) \/ Start(e) \/ Fail(e)
                              \/ End(e) \/ Cancel(e)
(* No fairness for requests, failed starts or cancels; a decision with an *)
(* event pending, the walk, readings, starts and ends come.               *)
Spec == /\ Init /\ [][Next]_vars
        /\ WF_vars(Decide) /\ WF_vars(WalkStep) /\ WF_vars(Read)
        /\ \A e \in Entries : WF_vars(Start(e)) /\ WF_vars(End(e))

TypeOK == /\ status \in [Entries -> Statuses]
          /\ arr \in [Entries -> 0..Cardinality(Entries)]
          /\ seq \in 1..(Cardinality(Entries) + 1)
          /\ meter \in [Pools -> Nat] /\ pending \in BOOLEAN
          /\ \A i \in 1..Len(todo) : todo[i] \in Entries
          /\ blk \subseteq Pools
(* What admission has let in on p: decided, reserved or running.         *)
In(p) == {x \in Entries : status[x] \in {"admitted", "reserved", "running"}
                          /\ p \in PoolsOf[x]}
(* No over-admission, between the decision and the start too: the slots, *)
(* the screen rule and the pool's own limit (never below its target,     *)
(* formal/admission_combined.tla:ExemptCeiling) hold over everything let  *)
(* in, decided but not yet started included.                              *)
NoOverAdmission ==
    \A p \in Pools :
        /\ Cardinality(In(p)) <= ConcOf[p]
        /\ ~ChainedOf[p] => Cardinality(In(p)) <= 1
        /\ meter[p] + SumOver(In(p) \cup Held(status, p))
               <= Max(CapOf[p], TargetOf[p])
(* No entry is admitted while an entry before it in the design's order,  *)
(* sharing a pool, still waits and could be served by a release. A step  *)
(* that admits e (it was absent or waiting) leaves no such entry waiting. *)
PriorityOrder ==
    [][\A e, f \in Entries :
          (/\ status[e] \in {"absent", "waiting"}
           /\ status'[e] \in {"admitted", "reserved"}
           /\ f # e /\ status'[f] = "waiting" /\ Share(f, e)
           /\ ~Hopeless(f))
          => ~Earlier(f, e, arr')
      ]_vars
(* A coordinator's waiting turn holds its pools ahead of the launches it  *)
(* asks for after it (docs/plan/notes/f1100-waiting-set.md). Stated by    *)
(* arrival alone: the order must give a turn its owner's class.           *)
OwnTurnFirst ==
    [][\A l, t \in Entries :
          (/\ Kind[t] = "turn" /\ Kind[l] = "launch" /\ Owner[t] = Owner[l]
           /\ status[l] \in {"absent", "waiting"}
           /\ status'[l] \in {"admitted", "reserved"}
           /\ status'[t] = "waiting" /\ Share(t, l) /\ ~Hopeless(t))
          => arr'[l] < arr'[t]
      ]_vars
(* Decide is maximal: with no event pending and no walk under way, every *)
(* waiting entry is refused, or an entry before it in the design's order  *)
(* that shares a pool and that a release could serve still waits (what   *)
(* a walk would find: a walk admits nothing more).                       *)
Blocker(f, e) == /\ status[f] = "waiting" /\ f # e /\ Share(f, e)
                 /\ Earlier(f, e, arr) /\ ~Hopeless(f)
ServedWhenFits ==
    ~pending /\ ~Walking
    => \A e \in Entries :
           status[e] = "waiting"
           => ~AllowedIn(e, status) \/ \E f \in Entries : Blocker(f, e)
(* Every waiting entry is served, unless the spend alone refuses it.     *)
EventuallyServed ==
    \A e \in Entries : status[e] = "waiting"
                       ~> (status[e] # "waiting" \/ Hopeless(e))
=======================================================================
