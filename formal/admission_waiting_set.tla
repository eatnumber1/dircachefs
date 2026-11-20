\* SPDX-License-Identifier: MIT
---------------------- MODULE admission_waiting_set ----------------------
(* Admission owns the waiting set. A refused job (a                       *)
(* launch, a coordinator's turn or a screen) waits as an entry of the     *)
(* set, not as a relaunch record. On an event (a request, a run's end, a  *)
(* reading, a reset, the window's or a token's, a failed start, a cancel; *)
(* never a timer) Decide walks the set                                    *)
(* in one transaction, by class then arrival, and reserves each entry     *)
(* that formal/admission_combined.tla:Allowed admits on every pool it     *)
(* charges, counting the reservations the walk has made. A refused entry  *)
(* blocks the later entries on its pools, unless it cannot fit before    *)
(* the pool's reset (Hopeless): then it keeps its place and runs at the   *)
(* reset. An entry the pace line alone holds blocks the ordinary entries  *)
(* after it, not an exempt one (a duty's or an outage's). Variant         *)
(* "design" is that; each other puts one mistake back. The design, the    *)
(* cells and the results: docs/plan/notes/f1100-waiting-set.md.           *)
EXTENDS Naturals, FiniteSets, Sequences
CONSTANTS Entries, Pools, Owner, Kind, ClassTable, DefaultClass, PriorityOf,
          ClaimOf, PoolsOf, CostOf, SpendOf, CapOf, TargetOf, ConcOf,
          ChainedOf, FreeOf, Queued, SendersOf, WindowTicks, Windows,
          SetVariant
VARIABLES status, arr, seq, meter, pending, todo, blk, pblk, tick, window,
          own, sent
vars == <<status, arr, seq, meter, pending, todo, blk, pblk, tick, window,
          own, sent>>
Range(f) == {f[x] : x \in DOMAIN f}
ASSUME /\ IsFiniteSet(Entries) /\ IsFiniteSet(Pools)
       /\ Kind \in [Entries -> {"launch", "turn", "screen"}]
       /\ DOMAIN ClassTable \subseteq Range(Owner)
       /\ ClassTable \in [DOMAIN ClassTable -> 1..3]
       /\ DefaultClass \in 1..3 /\ PriorityOf \in [Entries -> 1..3]
       /\ ClaimOf \in [Entries -> {"none", "deciding", "duty", "outage"}]
       /\ PoolsOf \in [Entries -> (SUBSET Pools) \ {{}}]
       /\ CostOf \in [Entries -> Nat] /\ SpendOf \in [Entries -> Nat]
       /\ \A e \in Entries : SpendOf[e] <= CostOf[e]
       /\ CapOf \in [Pools -> Nat] /\ TargetOf \in [Pools -> Nat]
       /\ ConcOf \in [Pools -> Nat] /\ ChainedOf \in [Pools -> BOOLEAN]
       /\ FreeOf \in [Pools -> BOOLEAN]
       /\ Queued \in Seq(Entries)
       /\ \A i, j \in 1..Len(Queued) : Queued[i] = Queued[j] => i = j
       /\ SendersOf \in [Entries -> SUBSET Range(Owner)]
       /\ WindowTicks \in Nat \ {0} /\ Windows \in Nat \ {0}
       /\ SetVariant \in {"design", "skip", "global", "startBeforeReserve",
                          "ownLaunchFirst", "hopelessBlocks", "dropHopeless",
                          "hopelessNow", "unclassed", "paceBlocksExempt",
                          "keepClass", "turnDispatches", "hopelessHeld"}
(* An entry's owner is the --coordinator NAME its request carries, own[e] *)
(* (Owner[e] when it asks), not a session: a turn that takes a deciding   *)
(* sender's better class carries that sender's name                       *)
(* (tools/agents/foreman_session.py:turn_coordinator), and so do the      *)
(* launches it starts (DCFS_COORDINATOR,                                  *)
(* tools/agents/foreman_session.py:run_batch). Its class is that name's   *)
(* in the class table (tools/agents/priority_class.py:class_of, which     *)
(* admission reads for a turn and a launch alike), and one default for a  *)
(* name the table does not name                                           *)
(* (tools/agents/priority_class.py:UNKNOWN_CLASS). "unclassed" gives such *)
(* a name no class, so each job ranks by the priority it asked with       *)
(* (tools/agents/admission_policy.py:inherited): a turn by the drainer's  *)
(* --priority 3, a launch by its launcher's.                              *)
NameClass(n) == IF n \in DOMAIN ClassTable THEN ClassTable[n]
                ELSE DefaultClass
Class(e) == IF own[e] \in DOMAIN ClassTable THEN ClassTable[own[e]]
            ELSE IF SetVariant = "unclassed" THEN PriorityOf[e]
            ELSE DefaultClass
(* An exempt claim, as formal/admission_combined.tla:Exempt in its        *)
(* design: a duty's or an outage's.                                       *)
Exempt(e) == ClaimOf[e] \in {"duty", "outage"}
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
(* "refused" is only dropHopeless's: refused for good, out of the set.    *)
Statuses == {"absent", "waiting", "admitted", "reserved", "running",
             "ended", "done", "refused"}
(* What occupies a slot, and what holds a charge, in a status map st.     *)
Slot(st, p) == {x \in Entries : st[x] \in {"reserved", "running"}
                                /\ p \in PoolsOf[x]}
Held(st, p) == {x \in Entries : st[x] \in {"reserved", "running", "ended"}
                                /\ p \in PoolsOf[x]}
(* The combined model's predicate on pool p, for entry e, over status     *)
(* map st: its meter is this pool's reading plus every held charge (the   *)
(* reservations of this walk included), its running set the entries with *)
(* a slot; its time is tick t of a window of WindowTicks, with pacing on  *)
(* or off (the pace line paces a chained pool only). The ramp, the        *)
(* reserve, the chain holds and planning's preferred work are fixed at    *)
(* nothing: the combined model checks those terms; this one checks the    *)
(* order of the set. A free pool (FreeOf: Yubaba, the NVIDIA free tier)   *)
(* is a pool with no meter, bounded by its slots alone; this model takes  *)
(* that as given.                                                         *)
P(p, e, st, t, pacing) == INSTANCE admission_combined WITH
    Coordinators <- Entries, Paused <- {}, MaxTurns <- 1,
    Cost <- CostOf[e], Spend <- 0, Ceiling <- CapOf[p] + TargetOf[p] + 1,
    Release <- "lag", HoldPaused <- FALSE,
    Duty <- {x \in Entries : ClaimOf[x] = "duty"},
    OutageRow <- {x \in Entries : ClaimOf[x] = "outage"},
    Cap <- CapOf[p], Target <- TargetOf[p], PoolReserve <- 0,
    RampTarget <- TargetOf[p], Ticks <- WindowTicks, RampTicks <- 0,
    PacingOn <- pacing, Chained <- ChainedOf[p], Conc <- ConcOf[p],
    MaxHold <- 0, OutageOpen <- TRUE, Variant <- "f1030",
    phase <- [x \in Entries |-> IF x \in Slot(st, p) THEN "running"
                                ELSE "idle"],
    done <- [x \in Entries |-> 0], spent <- 0,
    meter <- meter[p] + SumOver(Held(st, p)),
    held <- {}, ended <- {}, aged <- {},
    tick <- t, claim <- ClaimOf, chainHold <- 0, planned <- 0,
    readSince <- [x \in Entries |-> FALSE]
FreeSlot(p, st) == Cardinality(Slot(st, p)) < ConcOf[p]
(* x ranges over Entries so that the instance's constant Cost is          *)
(* substituted by a constant-level expression.                            *)
AllowedAt(e, st, t, pacing) ==
    \A x \in Entries :
        x = e => \A p \in PoolsOf[x] :
                     IF FreeOf[p] THEN FreeSlot(p, st)
                     ELSE P(p, x, st, t, pacing)!Allowed(x)
AllowedIn(e, st) == AllowedAt(e, st, tick, TRUE)
(* Fits the physical meter on every pool it charges                       *)
(* (formal/admission_combined.tla:Fits): a free slot, no screen in the    *)
(* way, and the reading and the held charges leave room under the pool's  *)
(* own limit.                                                             *)
FitsPhysical(e, st) ==
    \A x \in Entries :
        x = e => \A p \in PoolsOf[x] :
                     IF FreeOf[p] THEN FreeSlot(p, st)
                     ELSE P(p, x, st, tick, TRUE)!Fits
Nothing == [x \in Entries |-> "done"]
(* Hopeless: no release before the pool's reset lets it in. It is judged  *)
(* on this window's reading of the pool (the spend counted so far, which  *)
(* only grows until a reset, the window's or a token's:                   *)
(* HopelessUntilReset), with nothing reserved or running and the pace     *)
(* line where it stands at the reset, the target                          *)
(* (tools/agents/admission.py:pace_line). Not on a zero meter: the reset  *)
(* zeroes the meter, and on a zero meter nothing that fits an empty pool  *)
(* is hopeless, which is strict head of line (docs/plan/notes/            *)
(* f1100-waiting-set.md, "Hopeless, made precise"). A pacing refusal      *)
(* alone never makes an entry hopeless; it only waits. hopelessHeld       *)
(* judges it with the held charges and the slots counted, not as          *)
(* released, so a release in the window can make it fit again.            *)
HeldView == IF SetVariant = "hopelessHeld" THEN status ELSE Nothing
Hopeless(e) == ~AllowedAt(e, HeldView, WindowTicks, TRUE)
(* hopelessNow's looser judgement: on the pace line of this reading.      *)
WalkHopeless(e) == IF SetVariant = "hopelessNow"
                   THEN ~AllowedAt(e, Nothing, tick, TRUE)
                   ELSE Hopeless(e)
(* Refused by the pace line alone: admitted with pacing off.              *)
PaceOnly(e, st) ==
    ~AllowedAt(e, st, tick, TRUE) /\ AllowedAt(e, st, tick, FALSE)
(* The work for a free pool that a coordinator has queued in the set      *)
(* ahead (Queued, in the order it was queued).                            *)
FreeWork == {e \in Range(Queued) : \A p \in PoolsOf[e] : FreeOf[p]}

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

(* The pools a refused entry blocks for the rest of the walk: for every   *)
(* entry after it (blk), or, when the pace line alone holds it, for the   *)
(* ordinary entries after it (pblk; WalkStep).                            *)
Blocks(e) ==
    CASE SetVariant = "skip" -> {}
      [] SetVariant = "global" -> Pools
      [] SetVariant = "hopelessBlocks" -> PoolsOf[e]
      [] OTHER -> IF WalkHopeless(e) THEN {} ELSE PoolsOf[e]
Admits == IF SetVariant = "startBeforeReserve" THEN "admitted"
          ELSE "reserved"
Order(st, a) == Sorted({x \in Entries : st[x] = "waiting"}, a)
(* Decide is one ledger transaction. The model takes it as one entry per  *)
(* step (WalkStep, while todo is not empty) and lets no other action in   *)
(* until the walk ends, which is the same as one atomic step and keeps    *)
(* TLC from evaluating the whole walk as one nested expression.           *)
Walking == todo # <<>>

(* The queued work is in the set from the start, an event pending: the   *)
(* starter of the set launches it when a decision admits it, with no turn *)
(* of its coordinator (docs/plan/notes/f1100-waiting-set.md, "A held turn *)
(* and a free pool"). turnDispatches is today's: such a job asks only     *)
(* while a turn of its coordinator runs and dispatches it.                *)
QueuedIdx(e) == CHOOSE i \in 1..Len(Queued) : Queued[i] = e
InSet == IF SetVariant = "turnDispatches" THEN {} ELSE Range(Queued)
Init == /\ status = [e \in Entries |->
                        IF e \in InSet THEN "waiting" ELSE "absent"]
        /\ arr = [e \in Entries |-> IF e \in InSet THEN QueuedIdx(e) ELSE 0]
        /\ seq = Cardinality(InSet) + 1
        /\ meter = [p \in Pools |-> 0] /\ pending = (InSet # {})
        /\ todo = <<>> /\ blk = {} /\ pblk = {}
        /\ tick = 0 /\ window = 1
        /\ own = Owner /\ sent = [e \in Entries |-> {}]
(* A request: admission's check and the refusal's record are one ledger   *)
(* transaction, so a request joins the set and the set is decided in the  *)
(* same transaction.                                                      *)
Request(e) ==
    /\ ~Walking /\ status[e] = "absent"
    /\ SetVariant = "turnDispatches" /\ e \in Range(Queued)
       => \E t \in Entries : /\ Kind[t] = "turn" /\ Owner[t] = Owner[e]
                             /\ status[t] = "running"
    /\ arr' = [arr EXCEPT ![e] = seq] /\ seq' = seq + 1
    /\ status' = [status EXCEPT ![e] = "waiting"]
    /\ todo' = Order(status', arr') /\ blk' = {} /\ pblk' = {}
    /\ pending' = FALSE
    /\ UNCHANGED <<meter, tick, window, own, sent>>
(* The event-driven decision over the whole set.                          *)
Decide ==
    /\ ~Walking /\ pending
    /\ todo' = Order(status, arr) /\ blk' = {} /\ pblk' = {}
    /\ pending' = FALSE
    /\ UNCHANGED <<status, arr, seq, meter, tick, window, own, sent>>
(* The walk's next entry: reserved when it is unblocked and allowed,      *)
(* counting this walk's reservations; else it blocks its pools. It is     *)
(* held hard when a blocked pool or the predicate with pacing off refuses *)
(* it, and its pools go to blk; else the pace line alone holds it, at     *)
(* first hand or behind such an entry, and they go to pblk, which an      *)
(* exempt entry passes (DutyAdmitted; the design is in                    *)
(* docs/plan/notes/f1100-waiting-set.md, "An exempt entry and the pace    *)
(* line"). paceBlocksExempt lets no exempt entry pass pblk: a paced entry *)
(* blocks the exempt entries too. dropHopeless refuses a hopeless entry   *)
(* for good instead of keeping it.                                        *)
WalkStep ==
    /\ Walking
    /\ LET e == Head(todo)
           bar == IF Exempt(e) THEN blk ELSE blk \cup pblk
           ok == PoolsOf[e] \cap bar = {} /\ AllowedIn(e, status)
           hard == \/ PoolsOf[e] \cap blk # {}
                   \/ ~AllowedAt(e, status, tick, FALSE)
                   \/ SetVariant = "paceBlocksExempt"
           last == Tail(todo) = <<>>
       IN /\ status' = IF ok THEN [status EXCEPT ![e] = Admits]
                       ELSE IF SetVariant = "dropHopeless" /\ WalkHopeless(e)
                       THEN [status EXCEPT ![e] = "refused"]
                       ELSE status
          /\ blk' = IF last THEN {}
                    ELSE IF ok \/ ~hard THEN blk ELSE blk \cup Blocks(e)
          /\ pblk' = IF last THEN {}
                     ELSE IF ok \/ hard THEN pblk ELSE pblk \cup Blocks(e)
    /\ todo' = Tail(todo)
    /\ UNCHANGED <<arr, seq, meter, pending, tick, window, own, sent>>
(* The starter runs an admitted entry. Its charge is already held.        *)
Start(e) ==
    /\ ~Walking /\ status[e] \in {"reserved", "admitted"}
    /\ status' = [status EXCEPT ![e] = "running"]
    /\ UNCHANGED <<arr, seq, meter, pending, todo, blk, pblk, tick, window,
                   own, sent>>
(* A start that fails or crashes releases the charge: an event.           *)
Fail(e) ==
    /\ ~Walking /\ status[e] \in {"reserved", "admitted"}
    /\ status' = [status EXCEPT ![e] = "done"]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, seq, meter, todo, blk, pblk, tick, window, own,
                   sent>>
(* A run's end frees its slot (an event); its charge is held until a      *)
(* reading counts its spend, as formal/admission_reservation_release.tla  *)
(* releases on a reading after the lag.                                   *)
End(e) ==
    /\ ~Walking /\ status[e] = "running"
    /\ status' = [status EXCEPT ![e] = "ended"]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, seq, meter, todo, blk, pblk, tick, window, own,
                   sent>>
RECURSIVE SpendSum(_)
SpendSum(S) == IF S = {} THEN 0
               ELSE LET x == CHOOSE x \in S : TRUE
                    IN SpendOf[x] + SpendSum(S \ {x})
SumOverSpend(p) ==
    SpendSum({x \in Entries : status[x] = "ended" /\ p \in PoolsOf[x]})
(* A reading counts the ended runs' spend and releases their charges. A   *)
(* free pool has no meter.                                                *)
Read ==
    /\ ~Walking /\ \E x \in Entries : status[x] = "ended"
    /\ meter' = [p \in Pools |-> IF FreeOf[p] THEN 0
                                 ELSE meter[p] + SumOverSpend(p)]
    /\ status' = [x \in Entries |-> IF status[x] = "ended" THEN "done"
                                    ELSE status[x]]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, seq, todo, blk, pblk, tick, window, own, sent>>
(* The refresh unit's reading at a later time of the window: the pace     *)
(* line has risen, which is an event.                                     *)
Tick ==
    /\ ~Walking /\ tick < WindowTicks /\ tick' = tick + 1
    /\ pending' = TRUE
    /\ UNCHANGED <<status, arr, seq, meter, todo, blk, pblk, window, own,
                   sent>>
(* The pool's reset, at the window's end: a reading that counts nothing   *)
(* and releases the ended runs' charges; the reserved and running keep    *)
(* theirs into the new window. The model has Windows windows. A recorded  *)
(* reset token (tools/agents/dashboard_lanes.py:meter_reset, F1057)       *)
(* zeroes the meter mid-window and leaves the reset time where it was; to *)
(* the set it is this action, an event on which every hopeless entry is   *)
(* judged again. The model takes the reset at tick WindowTicks only.      *)
Reset ==
    /\ ~Walking /\ tick = WindowTicks /\ window < Windows
    /\ tick' = 0 /\ window' = window + 1
    /\ meter' = [p \in Pools |-> 0]
    /\ status' = [x \in Entries |-> IF status[x] = "ended" THEN "done"
                                    ELSE status[x]]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, seq, todo, blk, pblk, own, sent>>
Cancel(e) ==
    /\ ~Walking /\ status[e] = "waiting"
    /\ status' = [status EXCEPT ![e] = "done"]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, seq, meter, todo, blk, pblk, tick, window, own,
                   sent>>
(* A deciding message from sender s joins turn t's waiting entry. It      *)
(* keeps the entry's arrival (docs/plan/notes/f1100-waiting-set.md, "A    *)
(* message to a waiting turn"), and the entry takes the better of the two *)
(* classes, by carrying the sender's name, as                             *)
(* tools/agents/foreman_session.py:turn_coordinator does for a batch. The *)
(* entry changed, which is an event. keepClass keeps the entry's class.   *)
Message(t, s) ==
    /\ ~Walking /\ Kind[t] = "turn" /\ status[t] = "waiting"
    /\ s \in SendersOf[t] \ sent[t]
    /\ sent' = [sent EXCEPT ![t] = @ \cup {s}]
    /\ own' = IF SetVariant # "keepClass" /\ NameClass(s) < Class(t)
              THEN [own EXCEPT ![t] = s] ELSE own
    /\ pending' = TRUE
    /\ UNCHANGED <<status, arr, seq, meter, todo, blk, pblk, tick, window>>
Next == \/ Decide \/ WalkStep \/ Read \/ Tick \/ Reset
        \/ \E e \in Entries : \/ Request(e) \/ Start(e) \/ Fail(e)
                              \/ End(e) \/ Cancel(e)
                              \/ \E s \in SendersOf[e] : Message(e, s)
(* No fairness for requests, messages, failed starts or cancels; a        *)
(* decision with an event pending, the walk, readings, time, the reset,   *)
(* starts and ends come.                                                  *)
Spec == /\ Init /\ [][Next]_vars
        /\ WF_vars(Decide) /\ WF_vars(WalkStep) /\ WF_vars(Read)
        /\ WF_vars(Tick) /\ WF_vars(Reset)
        /\ \A e \in Entries : WF_vars(Start(e)) /\ WF_vars(End(e))

TypeOK == /\ status \in [Entries -> Statuses]
          /\ arr \in [Entries -> 0..Cardinality(Entries)]
          /\ seq \in 1..(Cardinality(Entries) + 1)
          /\ meter \in [Pools -> Nat] /\ pending \in BOOLEAN
          /\ \A i \in 1..Len(todo) : todo[i] \in Entries
          /\ blk \subseteq Pools /\ pblk \subseteq Pools
          /\ tick \in 0..WindowTicks /\ window \in 1..Windows
          /\ own \in [Entries -> Range(Owner)]
          /\ \A e \in Entries : sent[e] \subseteq SendersOf[e]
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
        /\ ~FreeOf[p] => meter[p] + SumOver(In(p) \cup Held(status, p))
                             <= Max(CapOf[p], TargetOf[p])
(* f waits before e in the design's order, shares a pool with it, and a   *)
(* release before the reset could serve it.                               *)
Blocker(f, e) == /\ status[f] = "waiting" /\ f # e /\ Share(f, e)
                 /\ Earlier(f, e, arr) /\ ~Hopeless(f)
(* f is held hard: the predicate with pacing off refuses it, or an entry  *)
(* held hard waits before it on a pool they share. Else a waiting entry   *)
(* is held by the pace line alone, at first hand or behind such an entry. *)
(* The recursion ends: each step goes to an entry earlier in the order.   *)
RECURSIVE HardHeld(_)
HardHeld(f) ==
    /\ status[f] = "waiting" /\ ~Hopeless(f)
    /\ \/ ~AllowedAt(f, status, tick, FALSE)
       \/ \E g \in Entries : Blocker(g, f) /\ HardHeld(g)
(* An exempt entry may pass an entry the pace line alone holds. HardHeld  *)
(* judges f on the state it is evaluated in, not on the walk's blk: a     *)
(* reservation the walk made after it reached f can make f hard. In the   *)
(* action properties PriorityOrder and OwnTurnFirst that state is the one *)
(* before the step that admits e, so such a reservation can only make f   *)
(* hard where the walk passed it, and the property stricter: it reports   *)
(* a pass the walk was allowed to make, never hides one. The state        *)
(* invariants ServedWhenFits and DutyAdmitted judge f after the walk, on  *)
(* every reservation it made: a later exempt entry's reservation can make *)
(* f hard there, and HardHeld carries that to every entry behind f,       *)
(* through an entry drawing two pools to another pool, so a second        *)
(* exempt entry still waiting would be excused by a blocker the walk saw  *)
(* as paced alone, and the invariant weaker. Hence OneExemptEntry, which  *)
(* each cell assumes: no other entry is reserved past a paced f on its    *)
(* pools (pblk blocks the ordinary ones), so after the walk only the one  *)
(* exempt entry's reservation can make f hard, and it no longer waits.    *)
Passes(e, f) == Exempt(e) /\ ~HardHeld(f)
OneExemptEntry == Cardinality({e \in Entries : Exempt(e)}) <= 1
(* No entry is admitted while an entry before it in the design's order,  *)
(* sharing a pool, still waits and could be served by a release, unless   *)
(* e is exempt and the pace line alone holds f. A step that admits e (it  *)
(* was absent or waiting) leaves no such entry waiting.                   *)
PriorityOrder ==
    [][\A e, f \in Entries :
          (/\ status[e] \in {"absent", "waiting"}
           /\ status'[e] \in {"admitted", "reserved"}
           /\ f # e /\ status'[f] = "waiting" /\ Share(f, e)
           /\ ~Hopeless(f) /\ ~Passes(e, f))
          => ~Earlier(f, e, arr')
      ]_vars
(* A waiting turn holds its pools ahead of the launches that carry its    *)
(* --coordinator name and ask after it (docs/plan/notes/                  *)
(* f1100-waiting-set.md, "One class per name"). Per name, not per         *)
(* session: a turn that took a deciding sender's name ranks with that     *)
(* sender's jobs, and the launches its coordinator started under its own  *)
(* name are another name's. Stated by arrival alone: the order must give  *)
(* a turn its name's class.                                               *)
OwnTurnFirst ==
    [][\A l, t \in Entries :
          (/\ Kind[t] = "turn" /\ Kind[l] = "launch" /\ own[t] = own[l]
           /\ status[l] \in {"absent", "waiting"}
           /\ status'[l] \in {"admitted", "reserved"}
           /\ status'[t] = "waiting" /\ Share(t, l) /\ ~Hopeless(t)
           /\ ~Passes(l, t))
          => arr'[l] < arr'[t]
      ]_vars
(* OwnTurnFirst without its exception for an exempt launch. The design    *)
(* breaks it where an exempt launch passes its name's turn                *)
(* (formal/MC_admission_waiting_set_turns_witness_exempt.cfg), so the     *)
(* exception is reached.                                                  *)
OwnTurnNeverPassed ==
    [][\A l, t \in Entries :
          (/\ Kind[t] = "turn" /\ Kind[l] = "launch" /\ own[t] = own[l]
           /\ status[l] \in {"absent", "waiting"}
           /\ status'[l] \in {"admitted", "reserved"}
           /\ status'[t] = "waiting" /\ Share(t, l) /\ ~Hopeless(t))
          => arr'[l] < arr'[t]
      ]_vars
(* Decide is maximal: with no event pending and no walk under way, every *)
(* waiting entry is refused, or a Blocker still waits (one held hard, for *)
(* an exempt entry): what a walk would find, so a walk admits nothing     *)
(* more.                                                                  *)
ServedWhenFits ==
    ~pending /\ ~Walking
    => \A e \in Entries :
           status[e] = "waiting"
           => \/ ~AllowedIn(e, status)
              \/ \E f \in Entries : Blocker(f, e) /\ ~Passes(e, f)
(* F888's guarantee over the set, as formal/admission_combined.tla:       *)
(* DutyAdmitted states it for one turn: with no event pending and no walk *)
(* under way, an exempt entry that fits the physical meter is not held    *)
(* back by the pace line, nor by an earlier entry the pace line alone     *)
(* holds; only an earlier entry held hard holds it.                       *)
DutyAdmitted ==
    ~pending /\ ~Walking
    => \A e \in Entries :
           (status[e] = "waiting" /\ Exempt(e) /\ FitsPhysical(e, status))
           => \E f \in Entries : Blocker(f, e) /\ HardHeld(f)
(* Every waiting entry is served, unless it cannot fit at the reset.     *)
EventuallyServed ==
    \A e \in Entries : status[e] = "waiting"
                       ~> (status[e] # "waiting" \/ Hopeless(e))
(* A hopeless entry that later entries pass keeps its place and is       *)
(* served at the reset (where PriorityOrder runs it before every entry    *)
(* after it that shares a pool), so passing never starves it: the work    *)
(* conservation of docs/plan/notes/f1100-waiting-set.md, "The design"     *)
(* (Decide, step 3), and "Hopeless, made precise". It may wait on only if *)
(* it is hopeless again in the model's last window.                       *)
PassedServedAtReset ==
    \A e \in Entries :
        (status[e] = "waiting" /\ Hopeless(e) /\ window < Windows)
        ~> (\/ status[e] \notin {"waiting", "refused"}
            \/ window = Windows /\ Hopeless(e))
(* An entry the pace line alone refuses is never hopeless to the walk,   *)
(* so it blocks the later entries on its pools: the pace line reaches the *)
(* target by the reset (docs/plan/notes/f1100-waiting-set.md, "Hopeless, *)
(* made precise").                                                        *)
PacedNeverHopeless ==
    \A e \in Entries :
        status[e] = "waiting" /\ PaceOnly(e, status) => ~WalkHopeless(e)
PacedBlocks ==
    [][Walking
       => LET e == Head(todo)
          IN (/\ PoolsOf[e] \cap blk = {} /\ PaceOnly(e, status)
              /\ Tail(todo) # <<>>)
             => PoolsOf[e] \subseteq blk' \cup pblk'
      ]_vars
(* Why judging Hopeless on this window's reading is sound: within a       *)
(* window an entry once hopeless stays hopeless, so no release before the *)
(* reset could serve it (the reading only grows until a reset, the        *)
(* window's or a token's; held charges and slots are already counted as   *)
(* released).                                                             *)
HopelessUntilReset ==
    [][\A e \in Entries : Hopeless(e) /\ window' = window => Hopeless(e)']_vars
(* HopelessUntilReset for a waiting entry, the only one the walk and the  *)
(* properties judge Hopeless of; HopelessUntilReset implies it. The       *)
(* control formal/known_bugs/admission_waiting_set_hopeless_held.cfg      *)
(* checks this form, so that its counterexample is a waiting entry, not   *)
(* one hopeless only of the slot it holds itself.                         *)
WaitingHopelessUntilReset ==
    [][\A e \in Entries :
          (/\ status[e] = "waiting" /\ status'[e] = "waiting"
           /\ Hopeless(e) /\ window' = window)
          => Hopeless(e)'
      ]_vars
(* Every job carrying one name, turn or launch, is in one class, the      *)
(* table's or the one default, so that the order cannot put a name's      *)
(* launches ahead of its waiting turn (docs/plan/notes/                   *)
(* f1100-waiting-set.md, "One class per name"). It holds by the           *)
(* definition of Class in every variant but unclassed, which no cell      *)
(* checks it under (unclassed is caught by OwnTurnFirst). Stated over the *)
(* jobs that have asked (TLC takes a constant invariant that is false for *)
(* an error, not a violation).                                            *)
OneClassPerOwner ==
    \A x, y \in Entries :
        (/\ status[x] # "absent" /\ status[y] # "absent" /\ own[x] = own[y])
        => Class(x) = Class(y)
(* A deciding message from a better class raises the turn's entry to that *)
(* class: an entry is never in a worse class than a sender whose message  *)
(* joined it.                                                             *)
InheritsBetterClass ==
    \A t \in Entries : \A s \in sent[t] : Class(t) <= NameClass(s)
(* A held turn leaves no free pool idle                                   *)
(* (docs/plan/notes/f1100-waiting-set.md, "A held turn and a free         *)
(* pool"): with no event pending and no walk under way, while a turn of a *)
(* coordinator waits, the work it queued for a free pool with a free slot *)
(* is not left unasked or waiting.                                        *)
FreePoolNotIdle ==
    ~pending /\ ~Walking
    => \A f \in FreeWork, t \in Entries :
           (/\ Kind[t] = "turn" /\ Owner[t] = Owner[f]
            /\ status[t] = "waiting"
            /\ \A p \in PoolsOf[f] : FreeSlot(p, status))
           => status[f] \notin {"absent", "waiting"}
=======================================================================
