\* SPDX-License-Identifier: MIT
-------------------------- MODULE mergegate_combined --------------------------
(***************************************************************************)
(* Every merge gate together, and the culprit pipeline. The gate rule is   *)
(* the parameter Gate, so that TLC shows which rule to choose. The note is *)
(* docs/plan/notes/test-regime-2026-10-29.md ("The bound", "Revision 1");  *)
(* formal/README.md, "The combined merge gate model", has the rules, the   *)
(* scenarios and what is left out. What grounds which part:                *)
(*   tools/agents/merge_lane.py: resolve_pass credits a pass only at a     *)
(*     commit on main (count's passPos, CIFinish); MAX_UNVERIFIED is N;    *)
(*     check_red_main exempts only the recorded fix (the strict red rule,  *)
(*     RedOK); --mark-red and clear_red are MarkRed and ClearRed.          *)
(*   docs/rules/process/broken-main-blocks-merges.md: the strict red rule. *)
(*   docs/rules/process/bound-unverified-merges.md: N = 16, a bisection of *)
(*     at most 4 runs (BisectBound, ASSUME CeilLog2(16) = 4).              *)
(*   F167 (no new reds): RedOK under proposed. F186 (the culprit finder    *)
(*     gets a model first): StartEpisode to ClearRed. F246 and F247 (two   *)
(*     reds whose fixes each affect the other's): scenario CombinedPair.   *)
(*   F277 (the pre-merge run is on the tree main fast-forwards to): a      *)
(*     merge's candidate tree is main plus the merge. F297 (the regime is  *)
(*     enstated) and F298 (the refusal's command ran no large test): why a *)
(*     pass must be backed by a run, PassBacked. F299 (a CI job that lists *)
(*     no test): CIStartEmpty and the bug flag CIEmptyCredit.              *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Tests,       \* the large tests
    Bugs,        \* the bug ids
    Merges,      \* the merges that want to land
    Kind,        \* [Merges -> {"code", "record"}]
    FP,          \* [Merges -> SUBSET Tests]: the fingerprints it changes
    Intro,       \* [Merges -> SUBSET Bugs]: the bugs it introduces
    Repair,      \* [Merges -> SUBSET Bugs]: the bugs it repairs
    BugTest,     \* [Bugs -> Tests]: the test a bug breaks
    Evid,        \* [Merges -> SUBSET Tests]: the lane's evidence, a subset of FP
    After,       \* [Merges -> SUBSET Merges]: landed before m is attempted
    Good,        \* the merges L1 speaks of: no worse than main, evidence for FP
    N,           \* the bound (16 in merge_lane; 2 or 3 stand for it)
    Gate,        \* "count", "pertest", "proposed" or "none"
    ForceStrict, \* the strict red rule even under "proposed" (a control)
    FlakeBudget, \* flaky reds that can show
    PreemptBudget, \* pre-emptions of the verifier
    CIEmptyCredit, \* bug: an empty CI run credits the whole tier
    VerifierCreditsTip \* bug: a finished run is recorded at the tip's version

None == "none"
\* No CI run in flight (a record, as TLC cannot compare a record with a string).
NoCI == [k |-> "none", p |-> 0]

ASSUME /\ Gate \in {"count", "pertest", "proposed", "none"}
       /\ \A m \in Merges :
              /\ Kind[m] \in {"code", "record"}
              /\ Evid[m] \subseteq FP[m]
              /\ Kind[m] = "record" => /\ FP[m] = {}
                                       /\ Intro[m] = {}
                                       /\ Repair[m] = {}
              /\ Intro[m] \cap Repair[m] = {}
              /\ \A b \in Intro[m] \cup Repair[m] : BugTest[b] \in FP[m]
       /\ Good \subseteq Merges

\* ceil(log2 n): the runs of one test that a bisection over n versions needs.
CeilLog2(n) == CHOOSE k \in 0..n : 2^k >= n /\ (k = 0 \/ 2^(k - 1) < n)
BisectBound == CeilLog2(N)

\* The bound of merge_lane (16) is 4 runs, the figure of the rule
\* bound-unverified-merges.md.
ASSUME CeilLog2(16) = 4

MaxV == Cardinality(Merges)
Versions == 0..MaxV

VARIABLES
    main,     \* the merges landed, in order
    live,     \* the bugs live at main's tip
    tr,       \* [Tests -> Seq(BOOLEAN)]: tr[t][v+1] is "t is red at version v"
    res,      \* the ledger: [Tests -> [Versions -> {"unknown","pass","red"}]]
    ranPass,  \* ghost: the (test, version) a run really passed
    ivr,      \* the verifier's runs in flight: (test, version) pairs
    stalled,  \* the verifier is pre-empted until Resume
    preempts, \* pre-emptions so far
    flakes,   \* flaky reds so far
    susp,     \* reds seen once, not yet re-run: (test, version) pairs
    ci,       \* the CI run in flight, or None
    passPos,  \* count's credited pass: a prefix of main
    cp,       \* the culprit pipeline's episode per test
    redRec    \* the escape record: [Tests -> fixing merge or None]

vars == <<main, live, tr, res, ranPass, ivr, stalled, preempts, flakes, susp, ci,
          passPos, cp, redRec>>

\* ---- derived -------------------------------------------------------------

MainSet == {main[i] : i \in 1..Len(main)}
Ver(t) == Len(tr[t]) - 1
RedAt(t, v) == tr[t][v + 1]
IsRed(t, lv) == \E b \in lv : BugTest[b] = t
RedNow(t) == IsRed(t, live)
Known(t, v) == res[t][v] # "unknown"
Max(a, b) == IF a >= b THEN a ELSE b

LastKnown(t) ==
    CHOOSE v \in 0..Ver(t) : Known(t, v) /\ \A w \in (v + 1)..Ver(t) : ~Known(t, w)
LastPass(t) ==
    CHOOSE v \in 0..Ver(t) : res[t][v] = "pass"
        /\ \A w \in (v + 1)..Ver(t) : res[t][w] # "pass"
Unknown(t) == Ver(t) - LastKnown(t)
Stale(t) == ~Known(t, Ver(t))

\* The version of t at the commit after the first p merges of main.
VerAt(t, p) == Cardinality({i \in 1..p : t \in FP[main[i]]})
\* The merge that made version v (v >= 1) of t.
MergeOfVer(t, v) ==
    main[CHOOSE i \in 1..Len(main) : t \in FP[main[i]] /\ VerAt(t, i) = v]
CodeSince ==
    Cardinality({i \in (passPos + 1)..Len(main) : Kind[main[i]] = "code"})

\* ---- the gate ------------------------------------------------------------

LiveAfter(m) == (live \cup Intro[m]) \ Repair[m]
RedAfter(m, t) == IsRed(t, LiveAfter(m))

\* The last known version of t once m has landed: m's evidence is a result
\* for the candidate fingerprint.
LastKnownWith(t, m) == IF t \in Evid[m] THEN Ver(t) + 1 ELSE LastKnown(t)

BoundOK(m) ==
    CASE Gate = "count" -> Kind[m] # "code" \/ CodeSince < N
      [] Gate = "pertest" -> \A t \in FP[m] : Ver(t) + 1 - LastPass(t) <= N
      [] Gate = "proposed" -> \A t \in FP[m] : Ver(t) + 1 - LastKnownWith(t, m) <= N
      [] OTHER -> TRUE

Strict == Gate # "proposed" \/ ForceStrict

RedOK(m) ==
    IF Kind[m] # "code" THEN TRUE
    ELSE IF Strict
         THEN /\ \A t \in FP[m] : redRec[t] = None \/ redRec[t] = m
              /\ \A t \in Evid[m] : ~RedAfter(m, t)
         ELSE \A t \in Evid[m] : RedAfter(m, t) => RedNow(t)

Allowed(m) == BoundOK(m) /\ RedOK(m)

\* ---- the ledger ----------------------------------------------------------

\* A result lands once: the first row for (t, v) stays.
Rec(t, v, o) == [res EXCEPT ![t][v] = IF @ = "unknown" THEN o ELSE @]

Land(m) ==
    /\ m \notin MainSet
    /\ After[m] \subseteq MainSet
    /\ Allowed(m)
    /\ main' = Append(main, m)
    /\ live' = LiveAfter(m)
    /\ tr' = [t \in Tests |->
                IF t \in FP[m] THEN Append(tr[t], RedAfter(m, t)) ELSE tr[t]]
    /\ res' = [t \in Tests |-> [v \in Versions |->
                IF t \in Evid[m] /\ v = Ver(t) + 1
                THEN (IF RedAfter(m, t) THEN "red" ELSE "pass")
                ELSE res[t][v]]]
    /\ ranPass' = ranPass \cup {<<t, Ver(t) + 1>> :
                                t \in {u \in Evid[m] : ~RedAfter(m, u)}}
    /\ UNCHANGED <<ivr, stalled, preempts, flakes, susp, ci, passPos, cp, redRec>>

\* ---- the verifier --------------------------------------------------------

VStart(t) ==
    /\ ~stalled
    /\ Stale(t)
    /\ \A r \in ivr : r[1] # t
    /\ ivr' = ivr \cup {<<t, Ver(t)>>}
    /\ UNCHANGED <<main, live, tr, res, ranPass, stalled, preempts, flakes, susp, ci,
                   passPos, cp, redRec>>

\* A run ends. It reports what its tree does, or a flaky red; a red goes to
\* susp, to be re-run, not to the ledger. With VerifierCreditsTip the result is
\* attached to the version at main's tip, not to the one the run tested.
VFinish(r) ==
    /\ r \in ivr
    /\ LET t == r[1]
           v == r[2]
           at == IF VerifierCreditsTip THEN Ver(t) ELSE v
       IN /\ ivr' = ivr \ {r}
          /\ \/ /\ ~RedAt(t, v)
                /\ res' = Rec(t, at, "pass")
                /\ ranPass' = ranPass \cup {<<t, v>>}
                /\ UNCHANGED <<flakes, susp>>
             \/ /\ RedAt(t, v)
                /\ susp' = IF Known(t, v) THEN susp ELSE susp \cup {r}
                /\ UNCHANGED <<res, ranPass, flakes>>
             \/ /\ ~RedAt(t, v)
                /\ flakes < FlakeBudget
                /\ flakes' = flakes + 1
                /\ susp' = susp \cup {r}
                /\ UNCHANGED <<res, ranPass>>
    /\ UNCHANGED <<main, live, tr, stalled, preempts, ci, passPos, cp, redRec>>

\* The verifier is pre-empted: its runs are lost, no row is.
Preempt ==
    /\ preempts < PreemptBudget
    /\ ivr' = {}
    /\ stalled' = TRUE
    /\ preempts' = preempts + 1
    /\ UNCHANGED <<main, live, tr, res, ranPass, flakes, susp, ci, passPos, cp, redRec>>

Resume ==
    /\ stalled
    /\ stalled' = FALSE
    /\ UNCHANGED <<main, live, tr, res, ranPass, ivr, preempts, flakes, susp, ci,
                   passPos, cp, redRec>>

\* A red seen once is run again; the rerun's result is the truth, so a
\* flaky red is discarded and a real one is believed.
Rerun(r) ==
    /\ r \in susp
    /\ LET t == r[1]
           v == r[2]
       IN /\ res' = Rec(t, v, IF RedAt(t, v) THEN "red" ELSE "pass")
          /\ ranPass' = IF RedAt(t, v) THEN ranPass ELSE ranPass \cup {r}
    /\ susp' = susp \ {r}
    /\ UNCHANGED <<main, live, tr, ivr, stalled, preempts, flakes, ci, passPos, cp,
                   redRec>>

\* ---- CI ------------------------------------------------------------------

CIStartFull ==
    /\ ci.k = "none"
    /\ ci' = [k |-> "full", p |-> Len(main)]
    /\ UNCHANGED <<main, live, tr, res, ranPass, ivr, stalled, preempts, flakes, susp,
                   passPos, cp, redRec>>

\* A run whose job lists no test (F299): it tests nothing.
CIStartEmpty ==
    /\ ci.k = "none"
    /\ ci' = [k |-> "empty", p |-> Len(main)]
    /\ UNCHANGED <<main, live, tr, res, ranPass, ivr, stalled, preempts, flakes, susp,
                   passPos, cp, redRec>>

\* The credit count gives a pass at the commit after p merges.
Credit(p) == IF Gate = "count" THEN Max(passPos, p) ELSE passPos

CIFinish ==
    /\ ci.k # "none"
    /\ ci' = NoCI
    /\ LET p == ci.p
           greens == {t \in Tests : ~RedAt(t, VerAt(t, p))}
       IN IF ci.k = "full"
          THEN /\ res' = [t \in Tests |-> [v \in Versions |->
                    IF t \in greens /\ v = VerAt(t, p) /\ res[t][v] = "unknown"
                    THEN "pass" ELSE res[t][v]]]
               /\ ranPass' = ranPass \cup {<<t, VerAt(t, p)>> : t \in greens}
               /\ susp' = susp \cup {<<t, VerAt(t, p)>> :
                                     t \in {u \in Tests \ greens :
                                            ~Known(u, VerAt(u, p))}}
               /\ passPos' = IF greens = Tests THEN Credit(p) ELSE passPos
          ELSE IF CIEmptyCredit
               THEN /\ res' = [t \in Tests |-> [v \in Versions |->
                         IF v = VerAt(t, p) THEN "pass" ELSE res[t][v]]]
                    /\ passPos' = Credit(p)
                    /\ UNCHANGED <<ranPass, susp>>
               ELSE UNCHANGED <<res, ranPass, susp, passPos>>
    /\ UNCHANGED <<main, live, tr, ivr, stalled, preempts, flakes, cp, redRec>>

\* ---- the culprit pipeline --------------------------------------------------

\* The nearest known version below h.
Below(t, h) ==
    CHOOSE k \in 0..(h - 1) : Known(t, k) /\ \A w \in (k + 1)..(h - 1) : ~Known(t, w)

StartEpisode(t) ==
    /\ cp[t].st = "idle"
    /\ \E h \in (cp[t].seen + 1)..Ver(t) :
        /\ res[t][h] = "red"
        /\ res[t][Below(t, h)] = "pass"
        /\ cp' = [cp EXCEPT ![t] = [st |-> "bisect", lo |-> Below(t, h), hi |-> h,
                                    runs |-> 0, c |-> None, seen |-> h]]
    /\ UNCHANGED <<main, live, tr, res, ranPass, ivr, stalled, preempts, flakes, susp,
                   ci, passPos, redRec>>

BisectStep(t) ==
    /\ cp[t].st = "bisect"
    /\ LET e == cp[t]
           mid == (e.lo + e.hi) \div 2
           isRed == RedAt(t, mid)
       IN IF e.hi - e.lo = 1
          THEN /\ cp' = [cp EXCEPT ![t].st = "found", ![t].c = MergeOfVer(t, e.hi)]
               /\ UNCHANGED <<res, ranPass>>
          ELSE /\ res' = Rec(t, mid, IF isRed THEN "red" ELSE "pass")
               /\ ranPass' = IF isRed THEN ranPass ELSE ranPass \cup {<<t, mid>>}
               /\ cp' = [cp EXCEPT
                           ![t].lo = IF isRed THEN e.lo ELSE mid,
                           ![t].hi = IF isRed THEN mid ELSE e.hi,
                           ![t].runs = e.runs + (IF Known(t, mid) THEN 0 ELSE 1)]
    /\ UNCHANGED <<main, live, tr, ivr, stalled, preempts, flakes, susp, ci, passPos,
                   redRec>>

\* The bugs of the culprit that still break t.
CulpritBugs(t) == {b \in Intro[cp[t].c] \cap live : BugTest[b] = t}

\* The escape record names the culprit's fix (merge_lane --mark-red).
MarkRed(t) ==
    /\ cp[t].st = "found"
    /\ redRec[t] = None
    /\ CulpritBugs(t) # {}
    /\ \E f \in Merges \ MainSet :
        /\ Repair[f] \cap CulpritBugs(t) # {}
        /\ redRec' = [redRec EXCEPT ![t] = f]
    /\ cp' = [cp EXCEPT ![t].st = "marked"]
    /\ UNCHANGED <<main, live, tr, res, ranPass, ivr, stalled, preempts, flakes, susp,
                   ci, passPos>>

\* The culprit was repaired before it was recorded: nothing to hand off.
CloseFixed(t) ==
    /\ cp[t].st = "found"
    /\ CulpritBugs(t) = {}
    /\ cp' = [cp EXCEPT ![t].st = "idle"]
    /\ UNCHANGED <<main, live, tr, res, ranPass, ivr, stalled, preempts, flakes, susp,
                   ci, passPos, redRec>>

\* The ledger shows t pass at main's tip: the record goes.
ClearRed(t) ==
    /\ redRec[t] # None
    /\ res[t][Ver(t)] = "pass"
    /\ redRec' = [redRec EXCEPT ![t] = None]
    /\ cp' = IF cp[t].st = "marked" THEN [cp EXCEPT ![t].st = "idle"] ELSE cp
    /\ UNCHANGED <<main, live, tr, res, ranPass, ivr, stalled, preempts, flakes, susp,
                   ci, passPos>>

\* ---- the spec ------------------------------------------------------------

Init ==
    /\ main = <<>>
    /\ live = {}
    /\ tr = [t \in Tests |-> <<FALSE>>]
    /\ res = [t \in Tests |-> [v \in Versions |-> IF v = 0 THEN "pass" ELSE "unknown"]]
    /\ ranPass = {<<t, 0>> : t \in Tests}
    /\ ivr = {}
    /\ stalled = FALSE
    /\ preempts = 0
    /\ flakes = 0
    /\ susp = {}
    /\ ci = NoCI
    /\ passPos = 0
    /\ cp = [t \in Tests |-> [st |-> "idle", lo |-> 0, hi |-> 0, runs |-> 0,
                              c |-> None, seen |-> 0]]
    /\ redRec = [t \in Tests |-> None]

Next ==
    \/ \E m \in Merges : Land(m)
    \/ \E t \in Tests : VStart(t) \/ StartEpisode(t) \/ BisectStep(t)
                        \/ MarkRed(t) \/ CloseFixed(t) \/ ClearRed(t)
    \/ \E r \in Tests \X Versions : VFinish(r) \/ Rerun(r)
    \/ Preempt \/ Resume \/ CIStartFull \/ CIStartEmpty \/ CIFinish

Spec == Init /\ [][Next]_vars

\* The landing attempts are fair: what the gate allows lands.
LandFair == \A m \in Merges : WF_vars(Land(m))

\* The verifier, CI and the pipeline run when they can; a stall ends. A full
\* CI run is strongly fair: CI also starts empty runs, and weak fairness
\* would let those alternate with the full runs for ever.
EnvFair ==
    /\ \A t \in Tests : /\ WF_vars(VStart(t))
                        /\ WF_vars(StartEpisode(t))
                        /\ WF_vars(BisectStep(t))
                        /\ WF_vars(MarkRed(t))
                        /\ WF_vars(CloseFixed(t))
                        /\ WF_vars(ClearRed(t))
    /\ \A r \in Tests \X Versions : WF_vars(VFinish(r)) /\ WF_vars(Rerun(r))
    /\ WF_vars(Resume)
    /\ SF_vars(CIStartFull)
    /\ WF_vars(CIFinish)

FairSpec == Spec /\ LandFair /\ EnvFair

\* Only the landing attempts are fair: the verifier may stay stalled for good.
LandFairSpec == Spec /\ LandFair

\* ---- safety --------------------------------------------------------------

TypeOK ==
    /\ main \in Seq(Merges)
    /\ live \subseteq Bugs
    /\ \A t \in Tests : tr[t] \in Seq(BOOLEAN)
    /\ res \in [Tests -> [Versions -> {"unknown", "pass", "red"}]]
    /\ ranPass \subseteq Tests \X Versions
    /\ ivr \subseteq Tests \X Versions
    /\ stalled \in BOOLEAN
    /\ preempts \in 0..PreemptBudget
    /\ flakes \in 0..FlakeBudget
    /\ susp \subseteq Tests \X Versions
    /\ ci \in [k : {"none", "full", "empty"}, p : 0..MaxV]
    /\ passPos \in 0..MaxV
    /\ redRec \in [Tests -> Merges \cup {None}]
    /\ \A t \in Tests : cp[t].st \in {"idle", "bisect", "found", "marked"}

\* S1: a pass is credited only for its own fingerprint: every ledger pass is
\* backed by a run that really passed at that very (test, version) (never a
\* pass for another fingerprint, nor from a CI run that tested nothing).
PassBacked ==
    \A t \in Tests : \A v \in Versions : res[t][v] = "pass" => <<t, v>> \in ranPass

\* A red in the ledger is a real red: a flaky red was discarded by its rerun.
RedIsReal ==
    \A t \in Tests : \A v \in 0..Ver(t) : res[t][v] = "red" => RedAt(t, v)

\* S2: what the gate leaves unknown per test never exceeds N.
UnknownBounded == \A t \in Tests : Unknown(t) <= N

\* The bisection runs at most ceil(log2 N) runs of the red test.
BisectWithinBound == \A t \in Tests : cp[t].runs <= BisectBound

\* C1, safety half: the culprit made the first red version, never a wrong one.
CulpritIsTransition ==
    \A t \in Tests : cp[t].st \in {"found", "marked"} =>
        /\ cp[t].hi - cp[t].lo = 1
        /\ RedAt(t, cp[t].hi) /\ ~RedAt(t, cp[t].lo)
        /\ cp[t].c = MergeOfVer(t, cp[t].hi)

\* A bisection only ever runs a confirmed red.
BisectsConfirmedReds ==
    \A t \in Tests : cp[t].st = "bisect" => res[t][cp[t].hi] = "red"

\* A pre-empted verifier loses no ledger row, and a row never changes.
ResultsKept ==
    [][\A t \in Tests : \A v \in Versions :
           res[t][v] # "unknown" => res'[t][v] = res[t][v]]_vars

\* ---- liveness ------------------------------------------------------------

\* L1: a merge that is no worse than main and brings its evidence lands.
\* It is the plain "eventually", <>, under fair landing attempts: the finite
\* scope has every merge attempted infinitely often, so a merge that only a
\* refusal keeps out never lands, and TLC finds that cycle.
L1 == \A m \in Good : <>(m \in MainSet)

\* L2, under a fair verifier: every test is known at the tip in the end.
L2 == \A t \in Tests : <>[](Known(t, Ver(t)))

\* C1: a confirmed red opens an episode, a bisection ends in a handoff, and
\* the fix the record names can then land.
NewRed(t) ==
    \E h \in (cp[t].seen + 1)..Ver(t) :
        res[t][h] = "red" /\ res[t][Below(t, h)] = "pass"

C1Opens == \A t \in Tests : (cp[t].st = "idle" /\ NewRed(t)) ~> (cp[t].st # "idle")
C1Hands == \A t \in Tests : (cp[t].st = "bisect") ~> (cp[t].st \in {"marked", "idle"})
C1FixLands ==
    \A t \in Tests : (redRec[t] # None) ~> (redRec[t] = None \/ redRec[t] \in MainSet)
=============================================================================
