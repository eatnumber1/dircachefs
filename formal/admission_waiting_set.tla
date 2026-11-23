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
(* blocks the later entries on its pools, unless it cannot fit before     *)
(* the pool's reset (Hopeless): then it keeps its place and runs at the   *)
(* reset. An entry the pace line alone holds blocks the ordinary entries  *)
(* after it, not an exempt one (one an open outage covers, or one on a    *)
(* change's path to landing, while pacing lives). An entry's priority is  *)
(* its work item's rank in one order, not its launcher's, and passes      *)
(* backward through prerequisites (F948). The order is changed without    *)
(* passing admission (ReRank, Close). Variant "design" is that; each      *)
(* other puts one mistake back. The design, the cells and the results:    *)
(* docs/plan/notes/f1100-waiting-set.md.                                  *)
EXTENDS Naturals, FiniteSets, Sequences
CONSTANTS Entries, Pools, Owner, Kind, ClassTable, DefaultClass, PriorityOf,
          ClaimOf, PoolsOf, CostOf, SpendOf, CapOf, TargetOf, ConcOf,
          ChainedOf, FreeOf, Queued, SendersOf, WindowTicks, Windows,
          SetVariant, Items, ItemOf, BaseRank, Covers, UnlocksOf,
          Reviewed, Reviewable, QuotaControl, ReRankable, Recurring,
          Emergency, Tokens
VARIABLES status, arr, meter, pending, todo, blk, pblk, tick, window,
          sent, ws, top, eff, rev, tokens
vars == <<status, arr, meter, pending, todo, blk, pblk, tick, window,
          sent, ws, top, eff, rev, tokens>>
Range(f) == {f[x] : x \in DOMAIN f}
ASSUME /\ IsFiniteSet(Entries) /\ IsFiniteSet(Pools)
       /\ Kind \in [Entries -> {"launch", "turn", "screen", "control"}]
       /\ DOMAIN ClassTable \subseteq Range(Owner)
       /\ ClassTable \in [DOMAIN ClassTable -> Nat]
       /\ DefaultClass \in Nat /\ PriorityOf \in [Entries -> Nat]
       /\ ClaimOf \in [Entries -> {"none", "deciding", "duty", "outage"}]
       /\ IsFiniteSet(Items) /\ ItemOf \in [Entries -> Items]
       /\ BaseRank \in [Items -> Nat \ {0}]
       /\ Covers \subseteq Items /\ ReRankable \subseteq Items
       /\ UnlocksOf \in [Entries -> SUBSET Items]
       /\ Reviewed \subseteq Items /\ Reviewable \subseteq Items
       /\ QuotaControl \subseteq Entries /\ Recurring \subseteq Entries
       /\ Emergency \subseteq Covers /\ Tokens \in Nat
       /\ PoolsOf \in [Entries -> (SUBSET Pools) \ {{}}]
       /\ CostOf \in [Entries -> [Pools -> Nat]]
       /\ SpendOf \in [Entries -> [Pools -> Nat]]
       /\ \A e \in Entries, p \in Pools : SpendOf[e][p] <= CostOf[e][p]
       /\ CapOf \in [Pools -> Nat] /\ TargetOf \in [Pools -> Nat]
       /\ ConcOf \in [Pools -> Nat] /\ ChainedOf \in [Pools -> BOOLEAN]
       /\ FreeOf \in [Pools -> BOOLEAN]
       /\ Queued \in Seq(Entries)
       /\ \A i, j \in 1..Len(Queued) : Queued[i] = Queued[j] => i = j
       /\ SendersOf \in [Entries -> SUBSET Items]
       /\ WindowTicks \in Nat \ {0} /\ Windows \in Nat \ {0}
       /\ SetVariant \in {"design", "skip", "global", "startBeforeReserve",
                          "ownLaunchFirst", "hopelessBlocks", "dropHopeless",
                          "hopelessNow", "unclassed", "paceBlocksExempt",
                          "keepClass", "turnDispatches", "hopelessHeld",
                          "launcherClass", "noInherit", "claimExempt",
                          "queuedReRank", "deadlocked",
                          "deadlockedNoBypass", "exemptByArrival",
                          "oneExemptPerPool", "tokenNoRejudge",
                          "meterDrop", "onePrice"}
(* One order of work items (russ, 2026-11-20, "I agree" to work priority  *)
(* alone, relayed in Main 871): russ's ranking, BaseRank (lower first,    *)
(* ties by arrival; an unranked item is given the last rank). An outage   *)
(* is russ or Main putting an item at the top of the order: rank 0. top   *)
(* is the order as russ and Main set it (Covers, the items open OUTAGE    *)
(* rows cover, at the start; ReRank and Close after); eff is the order    *)
(* admission walks by. In the design they are one: a change of the order  *)
(* takes effect without passing admission (russ, 2026-11-20, Main 872:    *)
(* "Make sure that there's no deadlock (such as being unable to submit a  *)
(* work priority change because of work priority being poorly             *)
(* ordered)"). queuedReRank makes the change a job of the set, whose      *)
(* start alone applies it.                                                *)
RankIn(S, i) == IF i \in S THEN 0 ELSE BaseRank[i]
SetMin(S) == CHOOSE m \in S : \A x \in S : m <= x
(* The work item an entry serves, ItemOf[e]: the row or change its run    *)
(* names (its step or --parent), whoever launched it. A change's path to  *)
(* landing (its reviews, deciding and other-family alike, its fix rounds  *)
(* when it needs them, its gate runs and its land) serves that change, so *)
(* it has the change's rank. Owner[e] is its launcher, the --coordinator  *)
(* NAME, which only the free-pool work a coordinator queued               *)
(* (FreePoolNotIdle) and launcherClass read. A message about an item      *)
(* joins a waiting turn (Message), which then serves that item too        *)
(* (Served).                                                              *)
(* The waiting set a rank is judged on: the one the walk started from     *)
(* while it walks (ws), so that the order is fixed for the walk. The      *)
(* order itself is judged on the set it orders (Order), the one after a   *)
(* request.                                                               *)
Waiting == IF todo # <<>> THEN ws
           ELSE {x \in Entries : status[x] = "waiting"}
(* Priority passes backward through prerequisites (russ, 2026-11-14, P2,  *)
(* docs/plan/followups/F941.tsv): an entry that unblocks other work       *)
(* (UnlocksOf: a coordinator's turn that dispatches workers for those     *)
(* items) takes the best rank among them; quota-control work              *)
(* (QuotaControl: F1030's duty) unblocks every other waiting entry, so it *)
(* takes the best rank waiting (Main 867 and 871: a dependency edge).     *)
(* The items an entry serves, which the properties judge it by: its own   *)
(* and every item whose message joined it, whatever the order was when    *)
(* the message came. The walk judges it by Served, the same set except in *)
(* keepClass, where a message changes nothing.                            *)
WorkServed(e) == {ItemOf[e]} \cup sent[e]
Served(e) == IF SetVariant = "keepClass" THEN {ItemOf[e]} ELSE WorkServed(e)
DirectItems(e) == Served(e) \cup UnlocksOf[e]
ControlItemsIn(W, e) ==
    IF e \in QuotaControl
    THEN UNION {DirectItems(x) : x \in W \ QuotaControl}
    ELSE {}
ControlItems(e) == ControlItemsIn(Waiting, e)
RankOfIn(S, W, e) == SetMin({RankIn(S, i) : i \in DirectItems(e)
                                                 \cup ControlItemsIn(W, e)})
RankOf(S, e) == RankOfIn(S, Waiting, e)
(* The same, on WorkServed, for the properties: a variant that changes    *)
(* Served changes the walk's ranks, not the ranks it is judged by.        *)
WorkDirectItems(e) == WorkServed(e) \cup UnlocksOf[e]
WorkControlItems(e) ==
    IF e \in QuotaControl
    THEN UNION {WorkDirectItems(x) : x \in Waiting \ QuotaControl}
    ELSE {}
(* The rank in the order russ and Main set, which the properties judge.   *)
WorkRank(e) == SetMin({RankIn(top, i) : i \in WorkDirectItems(e)
                                           \cup WorkControlItems(e)})
(* The rank the walk orders by. launcherClass is today's code: the class  *)
(* table's class of the launcher's name (tools/agents/                    *)
(* priority_class.py:class_of); unclassed ranks by the priority the job   *)
(* asked with (tools/agents/admission_policy.py:inherited); noInherit     *)
(* takes the item's rank and passes nothing back through prerequisites.   *)
(* exemptByArrival ranks every exempt entry first, not by its items'      *)
(* ranks: ahead of better-ranked work, and by arrival among themselves.   *)
NameClass(n) == IF n \in DOMAIN ClassTable THEN ClassTable[n]
                ELSE DefaultClass
(* What a configuration may override (`CreditPools <- CellCredit`); the   *)
(* defaults are the design's. SetPaceGate is the gate the pace line keeps *)
(* on a deciding claim, as formal/admission_combined.tla:PassesGate takes *)
(* it: "deciding", the design's, passes every one; "code", the code's     *)
(* stopgap (F1213), passes one of class 1 or of no class on the API       *)
(* credit and also a launch of any class elsewhere; "turnsPassed" and     *)
(* "week" each put one mistake back. CreditPools are the pools that are   *)
(* the API credit. NoCoordinator are the entries whose check names no     *)
(* coordinator, so they have no class; every other entry has its          *)
(* launcher's (tools/agents/priority_class.py:class_of).                  *)
SetPaceGate == "deciding"
CreditPools == {}
NoCoordinator == {}
ASSUME /\ SetPaceGate \in {"deciding", "code", "week", "turnsPassed"}
       /\ CreditPools \subseteq Pools /\ NoCoordinator \subseteq Entries
GateClassOne == {x \in Entries \ NoCoordinator : NameClass(Owner[x]) = 1}
ClassIn(W, e) ==
    CASE SetVariant = "launcherClass" -> NameClass(Owner[e])
      [] SetVariant = "exemptByArrival" /\ Served(e) \cap (eff \cup rev) # {}
         -> 0
      [] SetVariant = "unclassed" -> PriorityOf[e]
      [] SetVariant = "noInherit"
         -> SetMin({RankIn(eff, i) : i \in Served(e)})
      [] OTHER -> RankOfIn(eff, W, e)
Class(e) == ClassIn(Waiting, e)
(* On a change's path to landing (Main 878): derived from the item's own  *)
(* state, never a flag on the launch. rev holds the items that have       *)
(* reached review (a review round recorded for the step under             *)
(* docs/plan/review-findings/, or its land in progress); every run of     *)
(* such an item (its reviews, its fix rounds after a FIX, its gate runs   *)
(* and its land) is on its path. A step with no review yet is not, so its *)
(* first implementation run is not.                                       *)
OnPath(e) == Served(e) \cap rev # {}
(* Exempt from the pace line, the one stopgap until pacing is deleted     *)
(* (Main 871): an open outage covers the item, or the entry is on a       *)
(* change's path to landing. claimExempt is today's code: a typed claim   *)
(* on the launch, a duty's or an outage's.                                *)
WorkExempt(e) == WorkServed(e) \cap (top \cup rev) # {}
Exempt(e) == IF SetVariant = "claimExempt"
             THEN ClaimOf[e] \in {"duty", "outage"}
             ELSE Served(e) \cap eff # {} \/ OnPath(e)
(* The claim the combined model judges an entry by. An outage passes the  *)
(* pool's target up to its own limit (F998's OUTAGE_CEILING,              *)
(* formal/admission_combined.tla:ExemptCeiling; Main 867 and 871); the    *)
(* path to landing passes the pace line only and stays under the target,  *)
(* as a deciding review does today. Nothing passes the pool's own limit   *)
(* or a money gate.                                                       *)
ClaimFor(e) == IF SetVariant = "claimExempt" THEN ClaimOf[e]
               ELSE IF Served(e) \cap eff # {} THEN "outage"
               ELSE IF OnPath(e) THEN "deciding"
               ELSE "none"
(* The claim the properties judge by: the work's, in the order russ and   *)
(* Main set (top), whatever claim, order or Served the walk uses. In the  *)
(* design it is ClaimFor: eff is top and Served is WorkServed.            *)
WorkClaimFor(e) == IF WorkServed(e) \cap top # {} THEN "outage"
                   ELSE IF WorkServed(e) \cap rev # {} THEN "deciding"
                   ELSE "none"
ClaimMap == [x \in Entries |-> ClaimFor(x)]
WorkClaimMap == [x \in Entries |-> WorkClaimFor(x)]
(* An entry's cost is per pool: the code prices each pool by its own      *)
(* bound (tools/agents/admission.py:_price_pool), and a job of two models *)
(* is one entry that charges each pool its model's bound.                 *)
RECURSIVE SumOver(_, _)
SumOver(S, p) == IF S = {} THEN 0
                 ELSE LET x == CHOOSE x \in S : TRUE
                      IN CostOf[x][p] + SumOver(S \ {x}, p)
(* What admission charges entry x on pool p. onePrice, a known bug,       *)
(* charges every pool the cost of the cheapest pool the entry draws       *)
(* (PoolsOf[x]), as a cost of one number per entry would:                 *)
(* NoOverAdmission, which sums the true cost per pool (SumOver), catches  *)
(* it.                                                                    *)
Price(x, p) == IF SetVariant = "onePrice"
               THEN CHOOSE c \in {CostOf[x][q] : q \in PoolsOf[x]} :
                        \A q \in PoolsOf[x] : c <= CostOf[x][q]
               ELSE CostOf[x][p]
RECURSIVE PricedSum(_, _)
PricedSum(S, p) == IF S = {} THEN 0
                   ELSE LET x == CHOOSE x \in S : TRUE
                        IN Price(x, p) + PricedSum(S \ {x}, p)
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
(* reservations of this walk included), its running set the entries with  *)
(* a slot; its time is tick t of a window of WindowTicks, with pacing on  *)
(* or off (the pace line paces a chained pool only). The ramp, the        *)
(* reserve, the chain holds and planning's preferred work are fixed at    *)
(* nothing: the combined model checks those terms; this one checks the    *)
(* order of the set. A free pool (FreeOf: Yubaba, the NVIDIA free tier)   *)
(* is a pool with no meter, bounded by its slots alone; this model takes  *)
(* that as given. The exemption is the claim map cm's (ClaimMap for the   *)
(* walk, WorkClaimMap for the properties); Duty and OutageRow, constants  *)
(* of the instance, feed only the combined model's Request, which this    *)
(* instance never takes. The pace gate is SetPaceGate, on the entry's     *)
(* class and kind and on whether p is the API credit.                     *)
P(p, e, st, t, pacing, cm) == INSTANCE admission_combined WITH
    Coordinators <- Entries, Paused <- {}, MaxTurns <- 1,
    Cost <- Price(e, p), Spend <- 0, Ceiling <- CapOf[p] + TargetOf[p] + 1,
    Release <- "lag", HoldPaused <- FALSE,
    Duty <- {x \in Entries : ClaimOf[x] = "duty"},
    OutageRow <- Entries,
    Cap <- CapOf[p], Target <- TargetOf[p], PoolReserve <- 0,
    RampTarget <- TargetOf[p], Ticks <- WindowTicks, RampTicks <- 0,
    PacingOn <- pacing, Chained <- ChainedOf[p], Conc <- ConcOf[p],
    MaxHold <- 0, OutageOpen <- TRUE, Variant <- "f1030",
    PaceGate <- SetPaceGate, ClassOne <- GateClassOne,
    Classless <- NoCoordinator,
    Launches <- {x \in Entries : Kind[x] # "turn"},
    CreditPool <- p \in CreditPools,
    phase <- [x \in Entries |-> IF x \in Slot(st, p) THEN "running"
                                ELSE "idle"],
    done <- [x \in Entries |-> 0], spent <- 0,
    meter <- meter[p] + PricedSum(Held(st, p), p),
    held <- {}, ended <- {}, aged <- {},
    tick <- t, claim <- cm, chainHold <- 0,
    planned <- 0,
    readSince <- [x \in Entries |-> FALSE]
FreeSlot(p, st) == Cardinality(Slot(st, p)) < ConcOf[p]
(* Exempt on pool p: an outage's entry on every pool it draws, an entry   *)
(* on a change's path to landing only where p's gate passes its deciding  *)
(* claim (tools/agents/admission.py:_passes_pace_hold). With the design's *)
(* gate it is Exempt.                                                     *)
ExemptOn(e, p) ==
    /\ Exempt(e)
    /\ \/ ClaimFor(e) # "deciding"
       \/ P(p, e, status, tick, TRUE, ClaimMap)!PassesGate(e)
(* x ranges over Entries so that the instance's constant Cost is          *)
(* substituted by a constant-level expression.                            *)
AllowedBy(e, st, t, pacing, cm) ==
    \A x \in Entries :
        x = e => \A p \in PoolsOf[x] :
                     IF FreeOf[p] THEN FreeSlot(p, st)
                     ELSE P(p, x, st, t, pacing, cm)!Allowed(x)
(* The walk's predicate, and the properties' (on the work's claim).       *)
AllowedAt(e, st, t, pacing) == AllowedBy(e, st, t, pacing, ClaimMap)
AllowedIn(e, st) == AllowedAt(e, st, tick, TRUE)
WorkAllowedAt(e, st, t, pacing) == AllowedBy(e, st, t, pacing, WorkClaimMap)
WorkAllowedIn(e, st) == WorkAllowedAt(e, st, tick, TRUE)
(* Fits the physical meter on every pool it charges                       *)
(* (formal/admission_combined.tla:Fits): a free slot, no screen in the    *)
(* way, and the reading and the held charges leave room under the pool's  *)
(* own limit.                                                             *)
FitsPhysical(e, st) ==
    \A x \in Entries :
        x = e => \A p \in PoolsOf[x] :
                     IF FreeOf[p] THEN FreeSlot(p, st)
                     ELSE P(p, x, st, tick, TRUE, ClaimMap)!Fits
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
(* The properties judge it on the work's claim, the walk on its own.      *)
Hopeless(e) == ~WorkAllowedAt(e, HeldView, WindowTicks, TRUE)
(* hopelessNow's looser judgement: on the pace line of this reading.      *)
WalkHopeless(e) == IF SetVariant = "hopelessNow"
                   THEN ~AllowedAt(e, Nothing, tick, TRUE)
                   ELSE ~AllowedAt(e, HeldView, WindowTicks, TRUE)
(* Refused by the pace line alone: admitted with pacing off. Only the     *)
(* properties read it, so on the work's claim.                            *)
PaceOnly(e, st) ==
    ~WorkAllowedAt(e, st, tick, TRUE) /\ WorkAllowedAt(e, st, tick, FALSE)
(* The work for a free pool that a coordinator has queued in the set      *)
(* ahead (Queued, in the order it was queued).                            *)
FreeWork == {e \in Range(Queued) : \A p \in PoolsOf[e] : FreeOf[p]}

(* The order of the set over arrivals a: rank, then arrival.              *)
(* ownLaunchFirst ranks a launch before a turn of its rank.               *)
Tier(e) == IF SetVariant = "ownLaunchFirst" /\ Kind[e] = "turn" THEN 1
           ELSE 0
Before(W, x, y, a) ==
    \/ ClassIn(W, x) < ClassIn(W, y)
    \/ ClassIn(W, x) = ClassIn(W, y) /\ Tier(x) < Tier(y)
    \/ ClassIn(W, x) = ClassIn(W, y) /\ Tier(x) = Tier(y) /\ a[x] < a[y]
(* The design's order, in the order russ and Main set (top), which the    *)
(* properties judge by.                                                   *)
Earlier(x, y, a) == \/ WorkRank(x) < WorkRank(y)
                    \/ WorkRank(x) = WorkRank(y) /\ a[x] < a[y]
RECURSIVE Sorted(_, _, _)
Sorted(W, S, a) ==
    IF S = {} THEN <<>>
    ELSE LET m == CHOOSE m \in S : \A y \in S \ {m} : Before(W, m, y, a)
         IN <<m>> \o Sorted(W, S \ {m}, a)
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
Order(st, a) == LET W == {x \in Entries : st[x] = "waiting"}
                IN Sorted(W, W, a)
(* Decide is one ledger transaction. The model takes it as one entry per  *)
(* step (WalkStep, while todo is not empty) and lets no other action in   *)
(* until the walk ends, which is the same as one atomic step and keeps    *)
(* TLC from evaluating the whole walk as one nested expression.           *)
Walking == todo # <<>>
(* deadlocked and deadlockedNoBypass take admission as stuck: no request  *)
(* and no event makes it decide (EmergencyServed).                        *)
Stuck == SetVariant \in {"deadlocked", "deadlockedNoBypass"}

(* The queued work is in the set from the start, an event pending: the    *)
(* starter of the set launches it when a decision admits it, with no turn *)
(* of its coordinator (docs/plan/notes/f1100-waiting-set.md, "A held turn *)
(* and a free pool"). turnDispatches is today's: such a job asks only     *)
(* while a turn of its coordinator runs and dispatches it.                *)
QueuedIdx(e) == CHOOSE i \in 1..Len(Queued) : Queued[i] = e
InSet == IF SetVariant = "turnDispatches" THEN {} ELSE Range(Queued)
Init == /\ status = [e \in Entries |->
                        IF e \in InSet THEN "waiting" ELSE "absent"]
        /\ arr = [e \in Entries |-> IF e \in InSet THEN QueuedIdx(e) ELSE 0]
        /\ meter = [p \in Pools |-> 0] /\ pending = (InSet # {})
        /\ todo = <<>> /\ blk = {} /\ pblk = {}
        /\ tick = 0 /\ window = 1 /\ tokens = 0
        /\ sent = [e \in Entries |-> {}]
        /\ ws = {} /\ top = Covers /\ eff = Covers /\ rev = Reviewed
(* A request: admission's check and the refusal's record are one ledger   *)
(* transaction, so a request joins the set and the set is decided in the  *)
(* same transaction. A change of the order is no request (ReRank).        *)
(* An entry's arrival is its place among the waiting entries in the order *)
(* of their requests: e, arriving, takes the last place, and the others   *)
(* keep their order, numbered from 1 (ArrivalsDistinct). A recurring      *)
(* entry (Repeat) asks again at the last place. An entry that has left    *)
(* the set keeps its number until the next arrival renumbers it to 0.     *)
Arrive(e, st) ==
    LET W == {y \in Entries : st[y] = "waiting"}
    IN [x \in Entries |->
           IF x = e THEN Cardinality(W)
           ELSE IF x \in W
           THEN Cardinality({y \in W \ {e} : arr[y] <= arr[x]})
           ELSE 0]
Request(e) ==
    /\ ~Walking /\ status[e] = "absent" /\ Kind[e] # "control"
    /\ SetVariant = "turnDispatches" /\ e \in Range(Queued)
       => \E t \in Entries : /\ Kind[t] = "turn" /\ Owner[t] = Owner[e]
                             /\ status[t] = "running"
    /\ status' = [status EXCEPT ![e] = "waiting"]
    /\ arr' = Arrive(e, status')
    /\ todo' = IF Stuck THEN <<>> ELSE Order(status', arr')
    /\ blk' = {} /\ pblk' = {}
    /\ ws' = {x \in Entries : status'[x] = "waiting"}
    /\ pending' = FALSE
    /\ UNCHANGED <<meter, tick, window, sent, top, eff, rev>>
(* The event-driven decision over the whole set.                          *)
Decide ==
    /\ ~Stuck /\ ~Walking /\ pending
    /\ todo' = Order(status, arr) /\ blk' = {} /\ pblk' = {}
    /\ ws' = {x \in Entries : status[x] = "waiting"}
    /\ pending' = FALSE
    /\ UNCHANGED <<status, arr, meter, tick, window, sent, top,
                   eff, rev>>
(* The walk's next entry (docs/plan/notes/f1100-waiting-set.md, "An       *)
(* exempt entry and the pace line"): reserved when it is unblocked and    *)
(* allowed, counting this walk's reservations; else it blocks its pools.  *)
(* It is held hard when a blocked pool or the predicate with pacing off   *)
(* refuses it, and its pools go to blk; else the pace line alone holds    *)
(* it, at first hand or behind such an entry, and they go to pblk, which  *)
(* an exempt entry passes (ExemptAdmitted) on the pools it is exempt on   *)
(* (ExemptOn; the Set*Gate* properties). paceBlocksExempt lets no         *)
(* exempt entry pass pblk; oneExemptPerPool lets one pass only while no   *)
(* other exempt entry holds a slot on its pools; dropHopeless refuses a   *)
(* hopeless entry for good instead of keeping it.                         *)
WalkStep ==
    /\ Walking
    /\ LET e == Head(todo)
           other == \E x \in Entries \ {e} :
                        /\ Exempt(x) /\ Share(x, e)
                        /\ status[x] \in {"admitted", "reserved", "running"}
           bar == IF SetVariant = "oneExemptPerPool" /\ other
                  THEN blk \cup pblk
                  ELSE blk \cup {p \in pblk : ~ExemptOn(e, p)}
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
    (* ws is read only while the walk runs (Waiting): clear it at the  *)
    (* end, so that states differing only in a finished walk's set are *)
    (* one.                                                            *)
    /\ ws' = IF Tail(todo) = <<>> THEN {} ELSE ws
    /\ UNCHANGED <<arr, meter, pending, tick, window, sent,
                   top, eff, rev>>
(* The break-glass path (EmergencyServed): foreman finds an open          *)
(* emergency row covering the item before any admission code runs, and    *)
(* starts the work when the physical limits (the slots, the screen rule   *)
(* and the pool's own limit, which the providers and api_proxy hold       *)
(* outside admission) let it, recorded in the ledger as running.          *)
(* deadlockedNoBypass sends it through admission like any other entry.    *)
Bypass(e) ==
    /\ SetVariant # "deadlockedNoBypass"
    /\ ~Walking /\ status[e] = "waiting" /\ Served(e) \cap Emergency # {}
    /\ FitsPhysical(e, status)
    /\ status' = [status EXCEPT ![e] = "running"]
    /\ UNCHANGED <<arr, meter, pending, todo, blk, pblk, tick, window,
                   sent, ws, top, eff, rev>>
(* The starter runs an admitted entry. Its charge is already held. In     *)
(* queuedReRank the start of the order's job applies the order.           *)
Start(e) ==
    /\ ~Walking /\ status[e] \in {"reserved", "admitted"}
    /\ status' = [status EXCEPT ![e] = "running"]
    /\ eff' = IF Kind[e] = "control" THEN top ELSE eff
    /\ pending' = (pending \/ Kind[e] = "control")
    /\ UNCHANGED <<arr, meter, todo, blk, pblk, tick, window,
                   sent, ws, top, rev>>
(* A start that fails or crashes releases the charge: an event. The       *)
(* order's own job (queuedReRank) is not a run that can fail to start.    *)
Fail(e) ==
    /\ ~Walking /\ status[e] \in {"reserved", "admitted"}
    /\ Kind[e] # "control"
    /\ status' = [status EXCEPT ![e] = "done"]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, meter, todo, blk, pblk, tick, window,
                   sent, ws, top, eff, rev>>
(* A run's end frees its slot (an event); its charge is held until a      *)
(* reading counts its spend, as formal/admission_reservation_release.tla  *)
(* releases on a reading after the lag.                                   *)
End(e) ==
    /\ ~Walking /\ status[e] = "running"
    /\ status' = [status EXCEPT ![e] = "ended"]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, meter, todo, blk, pblk, tick, window,
                   sent, ws, top, eff, rev>>
RECURSIVE SpendSum(_, _)
SpendSum(S, p) == IF S = {} THEN 0
                  ELSE LET x == CHOOSE x \in S : TRUE
                       IN SpendOf[x][p] + SpendSum(S \ {x}, p)
SumOverSpend(p) ==
    SpendSum({x \in Entries : status[x] = "ended" /\ p \in PoolsOf[x]}, p)
(* A reading counts the ended runs' spend and releases their charges. A   *)
(* free pool has no meter.                                                *)
Read ==
    /\ ~Walking /\ \E x \in Entries : status[x] = "ended"
    /\ meter' = [p \in Pools |-> IF FreeOf[p] THEN 0
                                 ELSE meter[p] + SumOverSpend(p)]
    /\ status' = [x \in Entries |-> IF status[x] = "ended" THEN "done"
                                    ELSE status[x]]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, todo, blk, pblk, tick, window, sent, ws,
                   top, eff, rev>>
(* The refresh unit's reading at a later time of the window: the pace     *)
(* line has risen, which is an event.                                     *)
Tick ==
    /\ ~Walking /\ tick < WindowTicks /\ tick' = tick + 1
    /\ pending' = TRUE
    /\ UNCHANGED <<status, arr, meter, todo, blk, pblk, window,
                   sent, ws, top, eff, rev>>
(* The pool's reset, at the window's end: a reading that counts nothing   *)
(* and releases the ended runs' charges; the reserved and running keep    *)
(* theirs into the new window. TokenReset leaves time unchanged instead.  *)
Reset ==
    /\ ~Walking /\ tick = WindowTicks /\ window < Windows
    /\ tick' = 0 /\ window' = window + 1
    /\ meter' = [p \in Pools |-> 0]
    /\ status' = [x \in Entries |-> IF status[x] = "ended" THEN "done"
                                    ELSE status[x]]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, todo, blk, pblk, sent, ws, top, eff, rev>>
(* A recorded token zeroes one pool without moving its reset time         *)
(* (tools/agents/dashboard_lanes.py:meter_reset). That function records   *)
(* only an event, not a ledger release: ended charges stay until Read, as *)
(* tools/agents/admission_reservations.py:Ledger.reconcile still needs a  *)
(* covering reading or the window's end. Reserved and running stay too.   *)
(* Tokens bounds events per behaviour, not per window; none need come.    *)
(* tokenNoRejudge leaves the set asleep when a token makes room.          *)
TokenReset(p) ==
    /\ ~Walking /\ ~FreeOf[p] /\ tokens < Tokens
    /\ meter' = [meter EXCEPT ![p] = 0]
    /\ tokens' = tokens + 1
    /\ pending' = IF SetVariant = "tokenNoRejudge" THEN pending ELSE TRUE
    /\ UNCHANGED <<status, arr, todo, blk, pblk, tick, window,
                   sent, ws, top, eff, rev>>
(* meterDrop's bug: a pool's reading falls within its window, with no     *)
(* reset and no token (F948). It is neither of the steps that may end     *)
(* hopelessness, so HopelessUntilReset must catch it.                     *)
MeterDrop(p) ==
    /\ SetVariant = "meterDrop" /\ ~Walking /\ meter[p] > 0
    /\ meter' = [meter EXCEPT ![p] = 0]
    /\ pending' = TRUE
    /\ UNCHANGED <<status, arr, todo, blk, pblk, tick, window,
                   sent, ws, top, eff, rev>>
(* Cancelling a waiting job passes no admission: an event. The order's    *)
(* own job is not cancelled: a change of the order is undone by another.  *)
Cancel(e) ==
    /\ ~Walking /\ status[e] = "waiting" /\ Kind[e] # "control"
    /\ status' = [status EXCEPT ![e] = "done"]
    /\ pending' = TRUE
    /\ UNCHANGED <<arr, meter, todo, blk, pblk, tick, window,
                   sent, ws, top, eff, rev>>
(* A message about item s joins turn t's waiting entry. It keeps the      *)
(* entry's arrival (docs/plan/notes/f1100-waiting-set.md, "A message to   *)
(* a waiting turn"), and the entry serves s as well as its own items      *)
(* (Served), so it carries the best rank among them in whatever order is  *)
(* set later, as tools/agents/foreman_session.py:turn_coordinator takes a *)
(* deciding sender's better class for a batch today. The entry changed,   *)
(* which is an event. keepClass judges the entry by its own item alone.   *)
Message(t, s) ==
    /\ ~Walking /\ Kind[t] = "turn" /\ status[t] = "waiting"
    /\ s \in SendersOf[t] \ sent[t]
    /\ sent' = [sent EXCEPT ![t] = @ \cup {s}]
    /\ pending' = TRUE
    /\ UNCHANGED <<status, arr, meter, todo, blk, pblk, tick, window,
                   ws, top, eff, rev>>
(* russ or Main changes the order: an item to the top (an outage opened,  *)
(* or a re-rank to first) or back to its rank (the outage closed). It     *)
(* passes no admission, gate, review or land (Main 872 and 873: the       *)
(* ranking file, changed by its one tool, changes no work item), and it   *)
(* is an event. queuedReRank makes it a job of the set instead: the       *)
(* order's own job (Kind "control") joins the set, and only its start     *)
(* applies the new order.                                                 *)
SetOrder(new) ==
    /\ top' = new
    /\ IF SetVariant = "queuedReRank"
       THEN \E c \in Entries :
                /\ Kind[c] = "control" /\ status[c] \in {"absent", "done"}
                /\ status' = [status EXCEPT ![c] = "waiting"]
                /\ arr' = Arrive(c, status')
                /\ eff' = eff
       ELSE /\ eff' = new /\ UNCHANGED <<status, arr>>
    /\ pending' = TRUE
    /\ UNCHANGED <<meter, todo, blk, pblk, tick, window, sent, ws,
                   rev>>
ReRank(i) == ~Walking /\ i \in ReRankable \ top /\ SetOrder(top \cup {i})
Close(i) == ~Walking /\ i \in ReRankable \cap top /\ SetOrder(top \ {i})
(* A step reaches review: a run of an item that may (Reviewable) ended,   *)
(* and a review round is recorded for it. It passes no admission and is   *)
(* an event: the item's later runs are on its path to landing.            *)
ReachReview(i) ==
    /\ ~Walking /\ i \in Reviewable \ rev
    /\ \E e \in Entries : i \in Served(e) /\ status[e] \in {"ended", "done"}
    /\ rev' = rev \cup {i}
    /\ pending' = TRUE
    /\ UNCHANGED <<status, arr, meter, todo, blk, pblk, tick, window,
                   sent, ws, top, eff>>
(* Recurring work (a stream of better-ranked jobs) asks again once done.  *)
Repeat(e) ==
    /\ ~Walking /\ e \in Recurring /\ status[e] = "done"
    /\ status' = [status EXCEPT ![e] = "absent"]
    /\ UNCHANGED <<arr, meter, pending, todo, blk, pblk, tick, window,
                   sent, ws, top, eff, rev>>
NonTokenNext ==
        \/ Decide \/ WalkStep \/ Read \/ Tick \/ Reset
        \/ \E i \in ReRankable : ReRank(i) \/ Close(i)
        \/ \E i \in Reviewable : ReachReview(i)
        \/ \E e \in Entries : \/ Request(e) \/ Start(e) \/ Fail(e)
                              \/ End(e) \/ Cancel(e) \/ Repeat(e)
                              \/ Bypass(e)
                              \/ \E s \in SendersOf[e] : Message(e, s)
        \/ \E p \in Pools : MeterDrop(p)
Next == \/ NonTokenNext /\ UNCHANGED tokens
        \/ \E p \in Pools : TokenReset(p)
(* No fairness for requests, messages, failed starts, cancels, changes of *)
(* the order, repeats, reviews or tokens; a decision with an event        *)
(* pending, the walk, readings, time, the reset, starts and ends come.    *)
(* An end, and the start of the order's own job, are strongly fair: each  *)
(* needs ~Walking, and walks that requests, cancels and repeats start     *)
(* without end would otherwise disable it often enough that a run never   *)
(* ends, or the change of the order never applies. Main 973: widen only   *)
(* on a trace of starvation; no trace has shown another start starve, and *)
(* strong fairness on every start put hopelessBlocks and dropHopeless     *)
(* past their timeouts.                                                   *)
Spec == /\ Init /\ [][Next]_vars
        /\ WF_vars(Decide /\ UNCHANGED tokens)
        /\ WF_vars(WalkStep /\ UNCHANGED tokens)
        /\ WF_vars(Read /\ UNCHANGED tokens)
        /\ WF_vars(Tick /\ UNCHANGED tokens)
        /\ WF_vars(Reset /\ UNCHANGED tokens)
        /\ \A e \in Entries :
               /\ SF_vars(End(e) /\ UNCHANGED tokens)
               /\ WF_vars(Bypass(e) /\ UNCHANGED tokens)
        /\ \A e \in {c \in Entries : Kind[c] = "control"} :
               SF_vars(Start(e) /\ UNCHANGED tokens)
        /\ \A e \in {r \in Entries : Kind[r] # "control"} :
               WF_vars(Start(e) /\ UNCHANGED tokens)

TypeOK == /\ status \in [Entries -> Statuses]
          /\ arr \in [Entries -> 0..Cardinality(Entries)]
          /\ meter \in [Pools -> Nat] /\ pending \in BOOLEAN
          /\ \A i \in 1..Len(todo) : todo[i] \in Entries
          /\ blk \subseteq Pools /\ pblk \subseteq Pools
          /\ tick \in 0..WindowTicks /\ window \in 1..Windows
          /\ ws \subseteq Entries
          /\ top \subseteq Items /\ eff \subseteq Items
          /\ rev \subseteq Items /\ tokens \in 0..Tokens
          /\ \A e \in Entries : sent[e] \subseteq SendersOf[e]
(* What admission has let in on p: decided, reserved or running.          *)
In(p) == {x \in Entries : status[x] \in {"admitted", "reserved", "running"}
                          /\ p \in PoolsOf[x]}
(* No over-admission, between the decision and the start too: the slots,  *)
(* the screen rule and the pool's own limit (never below its target,      *)
(* formal/admission_combined.tla:ExemptCeiling) hold over everything let  *)
(* in, decided but not yet started included.                              *)
NoOverAdmission ==
    \A p \in Pools :
        /\ Cardinality(In(p)) <= ConcOf[p]
        /\ ~ChainedOf[p] => Cardinality(In(p)) <= 1
        /\ ~FreeOf[p] => meter[p] + SumOver(In(p) \cup Held(status, p), p)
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
    /\ \/ ~WorkAllowedAt(f, status, tick, FALSE)
       \/ \E g \in Entries : Blocker(g, f) /\ HardHeld(g)
(* An exempt entry may pass an entry the pace line alone holds: one that  *)
(* is not exempt itself, not held hard, and refused (the pace line at     *)
(* first hand) or behind an earlier entry. Not an exempt entry, nor one   *)
(* that fits and is merely later in a wrong walk (exemptByArrival). Every *)
(* property that uses it is an action property judged on the state before *)
(* the step that admits or leaves e, so only reservations made before e's *)
(* turn in the walk count, and any number of exempt entries may share a   *)
(* pool (oneExemptPerPool breaks the second).                             *)
Passes(e, f) ==
    /\ WorkExempt(e) /\ ~WorkExempt(f) /\ ~HardHeld(f)
    /\ \/ ~WorkAllowedIn(f, status)
       \/ \E g \in Entries : Blocker(g, f)
(* No entry is admitted while an entry before it in the design's order,   *)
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
(* A waiting turn holds its pools ahead of the launches that serve an     *)
(* item it serves, rank no better than it, and ask after it (F1083;       *)
(* docs/plan/notes/f1100-waiting-set.md, "What OwnTurnFirst guarantees"). *)
(* Stated by arrival alone: the order must give the turn its items' rank. *)
(* It has no exception for exempt work: the exemption is the item's       *)
(* (OnPath, Covers), so a turn and a launch of one item are exempt alike. *)
OwnTurnFirst ==
    [][\A l, t \in Entries :
          (/\ Kind[t] = "turn" /\ Kind[l] = "launch"
           /\ ItemOf[l] \in WorkServed(t)
           /\ WorkRank(t) <= WorkRank(l)
           /\ status[l] \in {"absent", "waiting"}
           /\ status'[l] \in {"admitted", "reserved"}
           /\ status'[t] = "waiting" /\ Share(t, l) /\ ~Hopeless(t))
          => arr'[l] < arr'[t]
      ]_vars
(* Decide is maximal: the walk leaves an entry waiting only when it is    *)
(* refused, or a Blocker still waits (one held hard, for an exempt        *)
(* entry), judged at its own turn in the walk, on the reservations made   *)
(* before it. EventuallyServed needs the walk to come after every event.  *)
ServedWhenFits ==
    [][Walking /\ status'[Head(todo)] = "waiting"
       => LET e == Head(todo)
          IN \/ ~WorkAllowedIn(e, status)
             \/ \E f \in Entries : Blocker(f, e) /\ ~Passes(e, f)
      ]_vars
(* F888's guarantee over the set, as formal/admission_combined.tla:       *)
(* DutyAdmitted states it for one turn, now for the pace line's stopgap   *)
(* exemption (Main 871: an open outage covers the item, or it is on a     *)
(* change's path to landing): an exempt entry the predicate with pacing   *)
(* off admits is not held back by the pace line, nor by an earlier entry  *)
(* the pace line alone holds; only an earlier entry held hard holds it.   *)
(* Judged at its own turn in the walk.                                    *)
ExemptAdmitted ==
    [][Walking /\ status'[Head(todo)] = "waiting"
       => LET e == Head(todo)
          IN (WorkExempt(e) /\ WorkAllowedAt(e, status, tick, FALSE))
             => \E f \in Entries : Blocker(f, e) /\ HardHeld(f)
      ]_vars
(* Every waiting entry is served, unless it cannot fit at the reset.      *)
EventuallyServed ==
    \A e \in Entries : status[e] = "waiting"
                       ~> (status[e] # "waiting" \/ Hopeless(e))
(* A hopeless entry that later entries pass keeps its place and is        *)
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
(* An entry the pace line alone refuses is never hopeless to the walk,    *)
(* so it blocks the later entries on its pools: the pace line reaches the *)
(* target by the reset (docs/plan/notes/f1100-waiting-set.md, "Hopeless,  *)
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
(* F1213: the code's gate in the walk, stated from the code, not through  *)
(* SetPaceGate or ExemptOn: tools/agents/admission.py:claim_pace_exempt   *)
(* on the API credit passes a deciding claim of class 1 or of no class;   *)
(* claim_week_pace_exempt elsewhere also passes a launch of any class.    *)
(* A deciding entry the gate fails on a pool that a paced entry before it *)
(* holds (pblk) waits; one the gate passes on every pool it draws is      *)
(* admitted where nothing holds it hard and the predicate with pacing off *)
(* admits it. Checked only in the gate's cells, with the code's gate.     *)
CodePasses(e, p) ==
    \/ e \in GateClassOne \cup NoCoordinator
    \/ p \notin CreditPools /\ Kind[e] # "turn"
GateHeldOn(e, S) ==
    WorkClaimFor(e) = "deciding"
    /\ \E p \in PoolsOf[e] \cap pblk \cap S : ~CodePasses(e, p)
GatePassesIn(e, S) ==
    /\ WorkClaimFor(e) = "deciding" /\ PoolsOf[e] \subseteq S
    /\ \A p \in PoolsOf[e] : CodePasses(e, p)
    /\ PoolsOf[e] \cap blk = {} /\ WorkAllowedAt(e, status, tick, FALSE)
SetWeekGateHeld ==
    [][Walking => (GateHeldOn(Head(todo), Pools \ CreditPools)
                   => status'[Head(todo)] = "waiting")]_vars
SetWeekGatePasses ==
    [][Walking => (GatePassesIn(Head(todo), Pools \ CreditPools)
                   => status'[Head(todo)] = Admits)]_vars
SetCreditGateHeld ==
    [][Walking => (GateHeldOn(Head(todo), CreditPools)
                   => status'[Head(todo)] = "waiting")]_vars
SetCreditGatePasses ==
    [][Walking => (GatePassesIn(Head(todo), CreditPools)
                   => status'[Head(todo)] = Admits)]_vars
(* The gate is judged on each pool alone (_passes_pace_hold asks one      *)
(* pool's rule): a deciding entry the gate passes on every pool a paced   *)
(* entry before it holds is admitted where nothing holds it hard and the  *)
(* predicate admits it, whatever the gate says of the pools no paced      *)
(* entry holds.                                                           *)
GatePerPool(e) ==
    /\ WorkClaimFor(e) = "deciding"
    /\ \A p \in PoolsOf[e] \cap pblk : CodePasses(e, p)
    /\ PoolsOf[e] \cap blk = {} /\ WorkAllowedIn(e, status)
SetGatePerPool ==
    [][Walking => (GatePerPool(Head(todo))
                   => status'[Head(todo)] = Admits)]_vars
(* Why judging Hopeless on this window's reading is sound: an entry once  *)
(* hopeless stays hopeless until a reset, so no release before that reset *)
(* could serve it (the reading only grows until a reset, the window's or  *)
(* a token's; held charges and slots are already counted as released).    *)
(* A change of its claim may lift its ceiling too (WorkClaimFor: an order *)
(* that puts an item it serves first makes it an outage's, up to the      *)
(* pool's limit); that change is an event, so the set is decided again.   *)
HopelessUntilReset ==
    [][\A e \in Entries :
          (/\ Hopeless(e) /\ window' = window /\ tokens' = tokens
           /\ WorkClaimFor(e)' = WorkClaimFor(e))
          => Hopeless(e)']_vars
(* HopelessUntilReset for a waiting entry, the only one the walk and the  *)
(* properties judge Hopeless of; HopelessUntilReset implies it. The       *)
(* control formal/known_bugs/admission_waiting_set_hopeless_held.cfg      *)
(* checks this form, so that its counterexample is a waiting entry, not   *)
(* one hopeless only of the slot it holds itself.                         *)
WaitingHopelessUntilReset ==
    [][\A e \in Entries :
          (/\ status[e] = "waiting" /\ status'[e] = "waiting"
           /\ Hopeless(e) /\ window' = window /\ tokens' = tokens
           /\ WorkClaimFor(e)' = WorkClaimFor(e))
          => Hopeless(e)'
      ]_vars
(* Priority belongs to the work (F948): an entry that has asked ranks no  *)
(* worse than any item it serves (WorkServed), nor than any item it       *)
(* unblocks (UnlocksOf, and for quota-control work every item waiting),   *)
(* whoever launched it. Stated over the jobs that have asked (TLC takes a *)
(* constant invariant that is false for an error, not a violation). The   *)
(* rank is the item's in the order russ and Main set (top), as WorkRank.  *)
RankFromWork ==
    \A e \in Entries :
        status[e] # "absent"
        => \A i \in WorkDirectItems(e) \cup WorkControlItems(e) :
               Class(e) <= RankIn(top, i)
(* Two waiting entries never share an arrival, so the order of the set is *)
(* total however often recurring work asks again.                         *)
ArrivalsDistinct ==
    \A x, y \in Entries :
        x # y /\ status[x] = "waiting" /\ status[y] = "waiting"
        => arr[x] # arr[y]
(* A message about a better ranked item raises the turn's entry to it: an *)
(* entry never ranks worse than an item whose message joined it, in the   *)
(* order russ and Main set (top).                                         *)
InheritsBetterClass ==
    \A t \in Entries : \A s \in sent[t] : Class(t) <= RankIn(top, s)
(* No deadlock on the order (russ, 2026-11-20, Main 872): an item russ or *)
(* Main puts first is served, unless it cannot fit before its pool's      *)
(* reset or is taken out of first place again. queuedReRank, where the    *)
(* change of the order waits in the set behind the work it would          *)
(* re-rank, breaks it.                                                    *)
TopServed ==
    \A e \in Entries :
        (status[e] = "waiting" /\ WorkServed(e) \cap top # {})
        ~> (\/ status[e] # "waiting" \/ Hopeless(e)
            \/ WorkServed(e) \cap top = {})
(* The break-glass path (russ, 2026-11-20, Main 875: "we also need a way  *)
(* to get emergency work (e.g. an outage) onto the list while bypassing   *)
(* the normal gates (such as if the pacing tooling deadlocks)"): work an  *)
(* open emergency row covers runs once the physical limits let it, even   *)
(* when admission never decides again. deadlocked disables Decide and the *)
(* walk; deadlockedNoBypass also sends the emergency work through them,   *)
(* and breaks it.                                                         *)
EmergencyServed ==
    \A e \in Entries :
        (status[e] = "waiting" /\ WorkServed(e) \cap Emergency # {})
        ~> (status[e] # "waiting" \/ ~FitsPhysical(e, Nothing))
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
