\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE mergegate_combined --------------------------
(***************************************************************************)
(* Every merge gate together, and the culprit pipeline. The gate rule is   *)
(* the parameter Gate, so that TLC shows which rule to choose. The note is *)
(* docs/plan/notes/test-regime-2026-10-29.md ("The bound", "Revision 1");  *)
(* formal/README.md, "The combined merge gate model", has the rules, the   *)
(* scenarios and what is left out. What grounds which part:                *)
(*   tools/agents/merge_lane.py: check_red_main exempts only the recorded  *)
(*     fix (the strict red rule, RedOK); --mark-red and clear_red are      *)
(*     MarkRed and ClearRed. Its bound on unverified merges (deleted       *)
(*     2026-10-30, russ's ruling; commit b61dce2b has it) is what N,       *)
(*     count and the pass rules (passPos, CIFinish) stand for: a pass was  *)
(*     credited only at a commit on main, and N was 16.                    *)
(*   docs/rules/process/broken-main-blocks-merges.md: the strict red rule. *)
(*   The bisection of at most 4 runs for N = 16 (BisectBound, ASSUME       *)
(*     CeilLog2(16) = 4) was the figure of the deleted bound's rule.       *)
(*   F167 (no new reds, turn a red green, freeze the rest): RedOK under    *)
(*     proposed and freeze. Its origin, steps 25.170 and 25.178 (each      *)
(*     could affect the other's red tests): scenario CombinedF167Origin.   *)
(*     F186 (the culprit finder gets a model first): StartEpisode to       *)
(*     ClearRed.                                                           *)
(*   Variant (e), the per-case freeze, and the race between a revert and a  *)
(*     forward fix (Main's proposal, russ 2026-10-30): Gate "percase",     *)
(*     PrepareRevert, SubmitForwardFix, Escalate.                          *)
(*   F277 (the pre-merge run is on the tree main fast-forwards to): a      *)
(*     merge's candidate tree is main plus the merge, and evidence is a    *)
(*     run on some tree, EvSet. F297 (the regime is enstated) and F298     *)
(*     (the refusal's command ran no large test): why a pass must be       *)
(*     backed by a run, PassBacked. F299 (a CI job that lists no test;     *)
(*     the fix: evidence needs executed == listed): the shapes of a run    *)
(*     that tests nothing, BadShapes, and the gate-side evidence Check.    *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Tests,       \* the large tests
    Cases,       \* the cases of the tests (a test is its cases)
    CaseOf,      \* [Cases -> Tests]
    Bugs,        \* the bug ids
    Merges,      \* the merges that want to land
    Kind,        \* [Merges -> {"code", "record"}]
    FP,          \* [Merges -> SUBSET Tests]: the fingerprints it changes
    Intro,       \* [Merges -> SUBSET Bugs]: the bugs it introduces
    Repair,      \* [Merges -> SUBSET Bugs]: the bugs it repairs
    BugTest,     \* [Bugs -> Tests]: the test a bug breaks
    BugCase,     \* [Bugs -> Cases]: the case it breaks, of that test
    Touch,       \* [Merges -> SUBSET Cases]: the cases whose inputs it changes
    RevertOf,    \* [Merges -> Merges \cup {"none"}]: m reverts RevertOf[m]
    Fwd,         \* the forward fixes: they exist once submitted
    Evid,        \* [Merges -> SUBSET Tests]: the tests the lane's run covers
    After,       \* [Merges -> SUBSET Merges]: landed before m is attempted
    Good,        \* a cross-check: the merges L1 speaks of, a subset of L1Set
    N,           \* the bound (16 in merge_lane; 2 or 3 stand for it)
    Gate,        \* "count", "pertest", "proposed", "freeze", "guarded", "percase", "none"
    ForceStrict, \* the strict red rule even under "proposed" (a control)
    PileCap,     \* "guarded": non-fixing merges onto a red test, since it went red
    Check,       \* the gate's evidence check, a subset of the four parts
    BadShapes,   \* the false results the environment can produce
    BadBudget,   \* false results that can show
    MainMoves,   \* a lane's evidence is taken on After[m]; main may move on
    FlakeBudget, \* flaky reds that can show
    PreemptBudget, \* pre-emptions of the verifier
    VerifierCreditsTip \* bug: a finished run is recorded at the tip's version

None == "none"
\* No CI run in flight (a record, as TLC cannot compare a record with a string).
NoCI == [k |-> "none", p |-> 0]

\* The parts of Check, and the shapes of a false result:
\*   list   the listing is not empty (F299: the shard listed 0 targets);
\*   exec   executed == listed (F299, "Executed 0 out of 19" read as a pass);
\*   marker the run wrote its completion marker;
\*   fp     the evidence is for the candidate's fingerprint (F277).
\*   flaky       a truly red fingerprint passes;
\*   stale       the evidence is for another version of the test (a run
\*               before a rebase);
\*   empty       the listing is empty: nothing runs, nothing fails;
\*   cachedzero  the listing is full, nothing executes: cached results;
\*   nomarker    the run was killed before its marker: partial results,
\*               no failure among them.
CheckParts == {"list", "exec", "marker", "fp"}
Shapes == {"flaky", "stale", "empty", "cachedzero", "nomarker"}
CIShapes == {"empty", "cachedzero", "nomarker"}

ASSUME /\ Gate \in {"count", "pertest", "proposed", "freeze", "guarded", "percase",
                     "none"}
       /\ Check \subseteq CheckParts
       /\ BadShapes \subseteq Shapes
       /\ CaseOf \in [Cases -> Tests]
       /\ \A b \in Bugs : /\ BugCase[b] \in Cases
                          /\ CaseOf[BugCase[b]] = BugTest[b]
       /\ \A m \in Merges :
              /\ Touch[m] \subseteq Cases
              /\ \A c \in Touch[m] : CaseOf[c] \in FP[m]
              /\ RevertOf[m] \in Merges \cup {None}
              \* A revert undoes its culprit: it brings back what the culprit
              \* repaired and repairs what it introduced.
              /\ RevertOf[m] # None =>
                     /\ FP[m] = FP[RevertOf[m]]
                     /\ Intro[m] = Repair[RevertOf[m]]
                     /\ Repair[m] = Intro[RevertOf[m]]
                     /\ RevertOf[m] \in After[m]
              /\ Kind[m] \in {"code", "record"}
              /\ Evid[m] \subseteq FP[m]
              /\ Kind[m] = "record" => /\ FP[m] = {}
                                       /\ Intro[m] = {}
                                       /\ Repair[m] = {}
              /\ Intro[m] \cap Repair[m] = {}
              /\ \A b \in Intro[m] \cup Repair[m] : BugTest[b] \in FP[m]
              \* A repair follows the merge that introduced the bug, so the
              \* bugs live on a set of merges are LiveOf(that set).
              /\ \A b \in Repair[m] :
                     \E i \in After[m] : b \in Intro[i]

\* L1's merges: no worse than main (it introduces no bug) and bringing its
\* evidence (for every test it changes). Derived from the scenario's data;
\* Good, the list the scenario author wrote, must be inside it.
\* Not the reverts and the forward fixes (the race between them is RedsResolve's)
\* and not a merge that waits for a revert (ConditionalLands).
Reverts == {m \in Merges : RevertOf[m] # None}
NoWorse(m) == Intro[m] = {}
Brings(m) == Evid[m] = FP[m]
L1Set == {m \in Merges \ (Reverts \cup Fwd) :
              NoWorse(m) /\ Brings(m) /\ After[m] \cap Reverts = {}}
AfterRevert == {m \in Merges \ (Reverts \cup Fwd) :
                    NoWorse(m) /\ Brings(m) /\ After[m] \cap Reverts # {}}
ASSUME Good \subseteq L1Set

\* ceil(log2 n): the runs of one test that a bisection over n versions needs.
CeilLog2(n) == CHOOSE k \in 0..n : 2^k >= n /\ (k = 0 \/ 2^(k - 1) < n)
BisectBound == CeilLog2(N)

\* The bound of merge_lane (16, deleted 2026-10-30, russ's ruling) was 4 runs,
\* the figure of its rule.
ASSUME CeilLog2(16) = 4

MaxV == Cardinality(Merges)
Versions == 0..MaxV

VARIABLES
    main,     \* the merges landed, in order
    live,     \* the bugs live at main's tip
    tr,       \* [Tests -> Seq(BOOLEAN)]: tr[t][v+1] is "t is red at version v"
    res,      \* the ledger: [Tests -> [Versions -> {"unknown","pass","red"}]]
    ranPass,  \* ghost: the (test, version) a run really passed
    ev,       \* the lane's evidence per merge: its shape and the tree it ran on
    bad,      \* false results so far
    pile,     \* [Tests -> n]: non-fixing merges onto the red test since it went red
    worse,    \* ghost: a merge with accepted evidence broke a case that passed
    prep,     \* the reverts made (PrepareRevert)
    sub,      \* the forward fixes submitted (SubmitForwardFix)
    esc,      \* the tests escalated: no remedy is admissible (Escalate)
    rem,      \* ghost: the first revert or forward fix to land, or None
    breach,   \* ghost: a non-fixing merge landed on a case the ledger knows red
    ivr,      \* the verifier's runs in flight: (test, version) pairs
    stalled,  \* the verifier is pre-empted until Resume
    preempts, \* pre-emptions so far
    flakes,   \* flaky reds so far
    susp,     \* reds seen once, not yet re-run: (test, version) pairs
    ci,       \* the CI run in flight, or None
    passPos,  \* count's credited pass: a prefix of main
    cp,       \* the culprit pipeline's episode per test
    redRec    \* the escape record: [Tests -> fixing merge or None]

ext == <<prep, sub, esc, rem, breach>>

vars == <<main, live, tr, res, ranPass, ev, bad, pile, worse, ext, ivr, stalled,
          preempts, flakes, susp, ci, passPos, cp, redRec>>

\* ---- derived -------------------------------------------------------------

MainSet == {main[i] : i \in 1..Len(main)}
Ver(t) == Len(tr[t]) - 1
RedAt(t, v) == tr[t][v + 1]
IsRed(t, lv) == \E b \in lv : BugTest[b] = t
IsRedCase(c, lv) == \E b \in lv : BugCase[b] = c
CasesOf(t) == {c \in Cases : CaseOf[c] = t}
RedNow(t) == IsRed(t, live)
CaseRedNow(c) == IsRedCase(c, live)
Known(t, v) == res[t][v] # "unknown"
Max(a, b) == IF a >= b THEN a ELSE b

LastKnown(t) ==
    CHOOSE v \in 0..Ver(t) : Known(t, v) /\ \A w \in (v + 1)..Ver(t) : ~Known(t, w)
LastPass(t) ==
    CHOOSE v \in 0..Ver(t) : res[t][v] = "pass"
        /\ \A w \in (v + 1)..Ver(t) : res[t][w] # "pass"
Unknown(t) == Ver(t) - LastKnown(t)
Stale(t) == ~Known(t, Ver(t))

\* A ledger row that says what the version really is. A false result (a
\* flaky pass, a result for another tree) is a row that is not sound; the
\* exposure of a test is the changes since its last sound row.
Sound(t, v) ==
    \/ res[t][v] = "pass" /\ ~RedAt(t, v)
    \/ res[t][v] = "red" /\ RedAt(t, v)
LastSound(t) ==
    CHOOSE v \in 0..Ver(t) : Sound(t, v) /\ \A w \in (v + 1)..Ver(t) : ~Sound(t, w)
Exposure(t) == Ver(t) - LastSound(t)

\* The version of t at the commit after the first p merges of main.
VerAt(t, p) == Cardinality({i \in 1..p : t \in FP[main[i]]})
\* The merge that made version v (v >= 1) of t.
MergeOfVer(t, v) ==
    main[CHOOSE i \in 1..Len(main) : t \in FP[main[i]] /\ VerAt(t, i) = v]
CodeSince ==
    Cardinality({i \in (passPos + 1)..Len(main) : Kind[main[i]] = "code"})

\* ---- the lane's evidence -------------------------------------------------

\* A tree is a set of merges; its bugs are the introduced and not repaired.
LiveOf(S) == UNION {Intro[x] : x \in S} \ UNION {Repair[x] : x \in S}
TT(t, S) == {x \in S : t \in FP[x]}

\* The merges the lane's run had: main at the time, or main now when the
\* scope has main not move (MainMoves false).
EvSet(m) == IF ev[m].cur THEN MainSet ELSE ev[m].set
LaneLive(m) == (LiveOf(EvSet(m)) \cup Intro[m]) \ Repair[m]
BaseLive(m) == LiveOf(EvSet(m))
LaneRedCase(m, c) == IsRedCase(c, LaneLive(m))
BaseRedCase(m, c) == IsRedCase(c, BaseLive(m))
LaneRed(m, t) == IsRed(t, LaneLive(m))
BaseRed(m, t) == IsRed(t, BaseLive(m))

\* What the run says of a case: its own tree's truth, except in the shapes
\* that read as a pass.
RepRedCase(m, c) ==
    IF ev[m].shape \in {"ok", "stale"} THEN LaneRedCase(m, c) ELSE FALSE
RepRed(m, t) == \E c \in CasesOf(t) : RepRedCase(m, c)

\* The run is for the candidate's fingerprint of t: no merge that changes t is
\* on one tree and not on the other.
ExactFP(m, t) == TT(t, EvSet(m)) = TT(t, MainSet)

\* The gate's check, part by part; a part not in Check is not run.
PassesList(m) == "list" \notin Check \/ ev[m].shape # "empty"
PassesExec(m) == "exec" \notin Check \/ ev[m].shape \notin {"cachedzero", "nomarker"}
PassesMarker(m) == "marker" \notin Check \/ ev[m].shape # "nomarker"
PassesFP(m) == "fp" \notin Check \/ \A t \in Evid[m] : ExactFP(m, t)
EvValid(m) == PassesList(m) /\ PassesExec(m) /\ PassesMarker(m) /\ PassesFP(m)

\* Evidence the check refuses counts as none: the merge is judged as one
\* that brought no run.
EvUsed(m) == IF EvValid(m) THEN Evid[m] ELSE {}

\* A run that executed, on the candidate's fingerprint, and passed.
Backs(m, t) ==
    ev[m].shape \in {"ok", "flaky", "stale"} /\ ExactFP(m, t) /\ ~RepRed(m, t)

\* ---- the gate ------------------------------------------------------------

LiveAfter(m) == (live \cup Intro[m]) \ Repair[m]
RedAfter(m, t) == IsRed(t, LiveAfter(m))
CaseRedAfter(m, c) == IsRedCase(c, LiveAfter(m))

\* The last known version of t once m has landed: m's evidence is a result
\* for the candidate fingerprint.
LastKnownWith(t, m) == IF t \in EvUsed(m) THEN Ver(t) + 1 ELSE LastKnown(t)

Unbounded == Gate \in {"proposed", "freeze", "guarded", "percase"}

BoundOK(m) ==
    CASE Gate = "count" -> Kind[m] # "code" \/ CodeSince < N
      [] Gate = "pertest" -> \A t \in FP[m] : Ver(t) + 1 - LastPass(t) <= N
      [] Unbounded -> \A t \in FP[m] : Ver(t) + 1 - LastKnownWith(t, m) <= N
      [] OTHER -> TRUE

Strict == Gate \in {"count", "pertest", "none"} \/ ForceStrict

\* What the evidence shows against the lane's own baseline (main as the lane
\* saw it): a test that is red after and was not red before, a case likewise,
\* a test or a case turned green.
NewRedTest(m) == \E t \in EvUsed(m) : RepRed(m, t) /\ ~BaseRed(m, t)
NewFailingCase(m) ==
    \E t \in EvUsed(m) : \E c \in CasesOf(t) :
        RepRedCase(m, c) /\ ~BaseRedCase(m, c)
TurnsTest(m) == \E t \in EvUsed(m) : BaseRed(m, t) /\ ~RepRed(m, t)
FixesTest(m, t) ==
    t \in EvUsed(m) /\ \E c \in CasesOf(t) : BaseRedCase(m, c) /\ ~RepRedCase(m, c)

\* What the gate knows of main: a test is red if its last known row is a red
\* (a verifier or CI result, or the culprit pipeline's), until a pass is
\* known. A red the ledger does not know yet freezes nothing.
KnownRed(t) == res[t][LastKnown(t)] = "red"

\* The red tests a code merge changes: the merge is onto a red test.
OntoRed(m) == {t \in FP[m] : KnownRed(t)}

\* A failing case of a test the ledger knows red (a run reports its cases),
\* and the failing cases whose inputs a merge changes.
KnownRedCase(c) == KnownRed(CaseOf[c]) /\ CaseRedNow(c)
TouchesRed(m) == {c \in Touch[m] : KnownRedCase(c)}
\* The merge turns one failing case of a test it covers green.
ImprovesCase(m) ==
    \E t \in EvUsed(m) : \E c \in CasesOf(t) : BaseRedCase(m, c) /\ ~RepRedCase(m, c)

RedOK(m) ==
    IF Kind[m] # "code" THEN TRUE
    ELSE IF Strict
         THEN /\ \A t \in FP[m] : redRec[t] = None \/ redRec[t] = m
              /\ \A t \in EvUsed(m) : ~RepRed(m, t)
         ELSE CASE Gate = "proposed" -> ~NewRedTest(m)
                \* F167 as written: no new red, and a merge onto a red test
                \* must turn a red green; the freeze stays for the rest.
                [] Gate = "freeze" ->
                       /\ ~NewRedTest(m)
                       /\ (OntoRed(m) = {} \/ TurnsTest(m))
                \* The two guards: no case that passed on main fails after, and
                \* a merge onto a red test that fixes none of its cases is capped.
                [] Gate = "guarded" ->
                       /\ ~NewFailingCase(m)
                       /\ \A t \in OntoRed(m) : FixesTest(m, t) \/ pile[t] < PileCap
                \* The per-case freeze (e): a merge that touches a failing case
                \* lands only if its own evidence turns a failing case green
                \* and shows no case worse; merges that touch no failing case
                \* are unaffected. (d) with its cap at zero, per case.
                [] Gate = "percase" ->
                       /\ ~NewFailingCase(m)
                       /\ (TouchesRed(m) = {} \/ ImprovesCase(m))
                [] OTHER -> TRUE

\* ---- reverts and forward fixes ------------------------------------------

\* A revert applies cleanly if no merge after its culprit changed a case it
\* changes.
AppliesCleanly(r) ==
    /\ RevertOf[r] \in MainSet
    /\ LET i == CHOOSE i \in 1..Len(main) : main[i] = RevertOf[r]
       IN \A j \in (i + 1)..Len(main) : Touch[main[j]] \cap Touch[r] = {}

\* A revert or a forward fix is dropped once what it repairs is gone.
Wanted(m) == Repair[m] \cap live # {}

\* The remedy on main as it is, with an honest run: the gate would admit it.
HonestWorse(m) ==
    \E t \in Evid[m] : \E c \in CasesOf(t) : ~CaseRedNow(c) /\ CaseRedAfter(m, c)
HonestImproves(m) ==
    \E t \in Evid[m] : \E c \in CasesOf(t) : CaseRedNow(c) /\ ~CaseRedAfter(m, c)
HonestAdmissible(m) ==
    /\ Evid[m] # {} /\ Wanted(m)
    /\ ~HonestWorse(m) /\ HonestImproves(m)
    /\ m \in Reverts => AppliesCleanly(m)

\* The remedies still open for t.
Remedies(t) == {m \in (Reverts \cup Fwd) \ MainSet : t \in FP[m]}

\* A remedy may land only once made: a revert by PrepareRevert, a forward fix by
\* SubmitForwardFix; and while it is wanted (and, a revert, applies).
RemedyOK(m) ==
    /\ m \in Reverts => m \in prep /\ Wanted(m) /\ AppliesCleanly(m)
    /\ m \in Fwd => m \in sub /\ Wanted(m)

Allowed(m) == BoundOK(m) /\ RedOK(m)

\* Non-fixing merges onto the red test t, since it went red or since its last
\* fix: by event, never by time. A merge that turns one of its cases green
\* starts the count again, as does a test the gate does not know red.
TurnsCaseNow(m, t) == \E c \in CasesOf(t) : CaseRedNow(c) /\ ~CaseRedAfter(m, c)
PileAfter(m, t) ==
    IF t \notin FP[m] THEN pile[t]
    ELSE IF ~KnownRed(t) \/ ~RedAfter(m, t) \/ TurnsCaseNow(m, t) THEN 0
    ELSE pile[t] + 1

\* A merge with accepted evidence broke a case that passed on main.
Regress(m) ==
    \E t \in EvUsed(m) : \E c \in CasesOf(t) : ~CaseRedNow(c) /\ CaseRedAfter(m, c)

\* A code merge changed a case the ledger knows red and turned no case green.
Breach(m) ==
    /\ Kind[m] = "code"
    /\ TouchesRed(m) # {}
    /\ ~\E c \in Cases : CaseRedNow(c) /\ ~CaseRedAfter(m, c)

\* ---- the ledger ----------------------------------------------------------

\* A result lands once: the first row for (t, v) stays.
Rec(t, v, o) == [res EXCEPT ![t][v] = IF @ = "unknown" THEN o ELSE @]

Fresh == [shape |-> "ok", cur |-> TRUE, set |-> {}]

Land(m) ==
    /\ m \notin MainSet
    /\ After[m] \subseteq MainSet
    /\ RemedyOK(m)
    /\ Allowed(m)
    /\ main' = Append(main, m)
    /\ live' = LiveAfter(m)
    /\ tr' = [t \in Tests |->
                IF t \in FP[m] THEN Append(tr[t], RedAfter(m, t)) ELSE tr[t]]
    /\ res' = [t \in Tests |-> [v \in Versions |->
                IF t \in EvUsed(m) /\ v = Ver(t) + 1
                THEN (IF RepRed(m, t) THEN "red" ELSE "pass")
                ELSE res[t][v]]]
    /\ ranPass' = ranPass \cup {<<t, Ver(t) + 1>> :
                                t \in {u \in EvUsed(m) : Backs(m, u)}}
    /\ ev' = [ev EXCEPT ![m] = Fresh]
    /\ pile' = [t \in Tests |-> PileAfter(m, t)]
    /\ worse' = (worse \/ Regress(m))
    /\ prep' = prep
    /\ sub' = sub
    /\ esc' = esc
    /\ rem' = (IF m \in Reverts \cup Fwd /\ rem = None THEN m ELSE rem)
    /\ breach' = (breach \/ Breach(m))
    /\ UNCHANGED <<bad, ivr, stalled, preempts, flakes, susp, ci, passPos, cp, redRec>>

\* ---- the lane ------------------------------------------------------------

\* The lane runs again on main as it is, honestly, once the gate refused its
\* evidence.
Redo(m) ==
    /\ m \notin MainSet
    /\ ~EvValid(m)
    /\ ev' = [ev EXCEPT ![m] = [shape |-> "ok", cur |-> ~MainMoves,
                                set |-> IF MainMoves THEN MainSet ELSE {}]]
    /\ UNCHANGED <<main, live, tr, res, ranPass, bad, pile, worse, ext, ivr, stalled,
                   preempts, flakes, susp, ci, passPos, cp, redRec>>

\* A run that is false: one of the shapes, within the budget. A stale run is
\* on an earlier main (a prefix of it).
RunBad(m, s) ==
    /\ s \in BadShapes
    /\ bad < BadBudget
    /\ m \notin MainSet
    /\ Evid[m] # {}
    /\ s # "stale" \/ Len(main) >= 1
    /\ ev' = [ev EXCEPT ![m] =
                IF s = "stale"
                THEN [shape |-> s, cur |-> FALSE,
                      set |-> {main[i] : i \in 1..(Len(main) - 1)}]
                ELSE [shape |-> s, cur |-> ~MainMoves,
                      set |-> IF MainMoves THEN MainSet ELSE {}]]
    /\ bad' = bad + 1
    /\ UNCHANGED <<main, live, tr, res, ranPass, pile, worse, ext, ivr, stalled, preempts,
                   flakes, susp, ci, passPos, cp, redRec>>

\* The culprit is known: the revert is made and run on its own tree (main as
\* it is, with the revert on it).
PrepareRevert(t) ==
    /\ cp[t].st \in {"found", "marked"}
    /\ \E r \in Reverts \ prep :
        /\ RevertOf[r] = cp[t].c
        /\ prep' = prep \cup {r}
        /\ ev' = [ev EXCEPT ![r] = [shape |-> "ok", cur |-> ~MainMoves,
                                    set |-> IF MainMoves THEN MainSet ELSE {}]]
    /\ UNCHANGED <<main, live, tr, res, ranPass, bad, pile, worse, sub, esc, rem,
                   breach, ivr, stalled, preempts, flakes, susp, ci, passPos, cp,
                   redRec>>

\* A forward fix is submitted, in parallel with the revert.
SubmitForwardFix(f) ==
    /\ f \in Fwd \ sub
    /\ f \notin MainSet
    /\ \E t \in FP[f] : cp[t].st \in {"found", "marked"}
    /\ sub' = sub \cup {f}
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, bad, pile, worse, prep, esc, rem,
                   breach, ivr, stalled, preempts, flakes, susp, ci, passPos, cp,
                   redRec>>

\* No remedy is admissible: the red is handed to a person, visibly.
Escalate(t) ==
    /\ Reverts \cup Fwd # {}
    /\ t \notin esc
    /\ cp[t].st \in {"found", "marked"}
    /\ KnownRed(t)
    /\ \A m \in Remedies(t) : ~HonestAdmissible(m)
    /\ esc' = esc \cup {t}
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, bad, pile, worse, prep, sub, rem,
                   breach, ivr, stalled, preempts, flakes, susp, ci, passPos, cp,
                   redRec>>

\* ---- the verifier --------------------------------------------------------

VStart(t) ==
    /\ ~stalled
    /\ Stale(t)
    /\ \A r \in ivr : r[1] # t
    /\ ivr' = ivr \cup {<<t, Ver(t)>>}
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, bad, pile, worse, ext, stalled,
                   preempts, flakes, susp, ci, passPos, cp, redRec>>

\* A run ends. It reports what its tree does, a flaky red, or a flaky pass; a
\* red goes to susp, to be re-run, not to the ledger, and a pass is not re-run.
\* With VerifierCreditsTip the result is attached to the version at main's tip,
\* not to the one the run tested.
VFinish(r) ==
    /\ r \in ivr
    /\ LET t == r[1]
           v == r[2]
           at == IF VerifierCreditsTip THEN Ver(t) ELSE v
       IN /\ ivr' = ivr \ {r}
          /\ \/ /\ ~RedAt(t, v)
                /\ res' = Rec(t, at, "pass")
                /\ ranPass' = ranPass \cup {<<t, v>>}
                /\ UNCHANGED <<flakes, susp, bad>>
             \/ /\ RedAt(t, v)
                /\ susp' = IF Known(t, v) THEN susp ELSE susp \cup {r}
                /\ UNCHANGED <<res, ranPass, flakes, bad>>
             \/ /\ ~RedAt(t, v)
                /\ flakes < FlakeBudget
                /\ flakes' = flakes + 1
                /\ susp' = susp \cup {r}
                /\ UNCHANGED <<res, ranPass, bad>>
             \/ /\ RedAt(t, v)
                /\ "flaky" \in BadShapes
                /\ bad < BadBudget
                /\ bad' = bad + 1
                /\ res' = Rec(t, at, "pass")
                /\ ranPass' = ranPass \cup {<<t, v>>}
                /\ UNCHANGED <<flakes, susp>>
    /\ UNCHANGED <<main, live, tr, ev, pile, worse, ext, stalled, preempts, ci, passPos,
                   cp, redRec>>

\* The verifier is pre-empted: its runs are lost, no row is.
Preempt ==
    /\ preempts < PreemptBudget
    /\ ivr' = {}
    /\ stalled' = TRUE
    /\ preempts' = preempts + 1
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, bad, pile, worse, ext, flakes, susp,
                   ci, passPos, cp, redRec>>

Resume ==
    /\ stalled
    /\ stalled' = FALSE
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, bad, pile, worse, ext, ivr, preempts,
                   flakes, susp, ci, passPos, cp, redRec>>

\* A red seen once is run again; the rerun's result is the truth, so a
\* flaky red is discarded and a real one is believed.
Rerun(r) ==
    /\ r \in susp
    /\ LET t == r[1]
           v == r[2]
       IN /\ res' = Rec(t, v, IF RedAt(t, v) THEN "red" ELSE "pass")
          /\ ranPass' = IF RedAt(t, v) THEN ranPass ELSE ranPass \cup {r}
    /\ susp' = susp \ {r}
    /\ UNCHANGED <<main, live, tr, ev, bad, pile, worse, ext, ivr, stalled, preempts,
                   flakes, ci, passPos, cp, redRec>>

\* ---- CI ------------------------------------------------------------------

CIStartFull ==
    /\ ci.k = "none"
    /\ ci' = [k |-> "full", p |-> Len(main)]
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, bad, pile, worse, ext, ivr, stalled,
                   preempts, flakes, susp, passPos, cp, redRec>>

\* A run that tests nothing (F299), one of the CI shapes.
CIStartBad(k) ==
    /\ ci.k = "none"
    /\ k \in BadShapes \cap CIShapes
    /\ bad < BadBudget
    /\ ci' = [k |-> k, p |-> Len(main)]
    /\ bad' = bad + 1
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, pile, worse, ext, ivr, stalled,
                   preempts, flakes, susp, passPos, cp, redRec>>

\* The check refuses a CI run of this shape: the listing, executed == listed
\* (a killed run has no count either), the marker.
Caught(k) ==
    \/ k = "empty" /\ "list" \in Check
    \/ k = "cachedzero" /\ "exec" \in Check
    \/ k = "nomarker" /\ ("marker" \in Check \/ "exec" \in Check)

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
          ELSE IF ~Caught(ci.k)
               THEN /\ res' = [t \in Tests |-> [v \in Versions |->
                         IF v = VerAt(t, p) THEN "pass" ELSE res[t][v]]]
                    /\ passPos' = Credit(p)
                    /\ UNCHANGED <<ranPass, susp>>
               ELSE UNCHANGED <<res, ranPass, susp, passPos>>
    /\ UNCHANGED <<main, live, tr, ev, bad, pile, worse, ext, ivr, stalled, preempts,
                   flakes, cp, redRec>>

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
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, bad, pile, worse, ext, ivr, stalled,
                   preempts, flakes, susp, ci, passPos, redRec>>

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
    /\ UNCHANGED <<main, live, tr, ev, bad, pile, worse, ext, ivr, stalled, preempts, flakes,
                   susp, ci, passPos, redRec>>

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
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, bad, pile, worse, ext, ivr, stalled,
                   preempts, flakes, susp, ci, passPos>>

\* The culprit was repaired before it was recorded: nothing to hand off.
CloseFixed(t) ==
    /\ cp[t].st = "found"
    /\ CulpritBugs(t) = {}
    /\ cp' = [cp EXCEPT ![t].st = "idle"]
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, bad, pile, worse, ext, ivr, stalled,
                   preempts, flakes, susp, ci, passPos, redRec>>

\* The ledger shows t pass at main's tip: the record goes.
ClearRed(t) ==
    /\ redRec[t] # None
    /\ res[t][Ver(t)] = "pass"
    /\ redRec' = [redRec EXCEPT ![t] = None]
    /\ cp' = IF cp[t].st = "marked" THEN [cp EXCEPT ![t].st = "idle"] ELSE cp
    /\ UNCHANGED <<main, live, tr, res, ranPass, ev, bad, pile, worse, ext, ivr, stalled,
                   preempts, flakes, susp, ci, passPos>>

\* ---- the spec ------------------------------------------------------------

Init ==
    /\ main = <<>>
    /\ live = {}
    /\ tr = [t \in Tests |-> <<FALSE>>]
    /\ res = [t \in Tests |-> [v \in Versions |-> IF v = 0 THEN "pass" ELSE "unknown"]]
    /\ ranPass = {<<t, 0>> : t \in Tests}
    /\ ev = [m \in Merges |->
              IF MainMoves THEN [shape |-> "ok", cur |-> FALSE, set |-> After[m]]
              ELSE Fresh]
    /\ bad = 0
    /\ pile = [t \in Tests |-> 0]
    /\ worse = FALSE
    /\ prep = {}
    /\ sub = {}
    /\ esc = {}
    /\ rem = None
    /\ breach = FALSE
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
    \/ \E m \in Merges : Land(m) \/ Redo(m) \/ \E s \in Shapes : RunBad(m, s)
                        \/ SubmitForwardFix(m)
    \/ \E t \in Tests : PrepareRevert(t) \/ Escalate(t)
    \/ \E t \in Tests : VStart(t) \/ StartEpisode(t) \/ BisectStep(t)
                        \/ MarkRed(t) \/ CloseFixed(t) \/ ClearRed(t)
    \/ \E r \in Tests \X Versions : VFinish(r) \/ Rerun(r)
    \/ Preempt \/ Resume \/ CIStartFull \/ CIFinish
    \/ \E k \in CIShapes : CIStartBad(k)

Spec == Init /\ [][Next]_vars

\* The landing attempts are fair: what the gate allows lands, and a lane
\* whose evidence the gate refused runs again.
LandFair ==
    /\ \A m \in Merges : /\ WF_vars(Land(m)) /\ WF_vars(Redo(m))
                        /\ WF_vars(SubmitForwardFix(m))
    /\ \A t \in Tests : WF_vars(PrepareRevert(t)) /\ WF_vars(Escalate(t))

\* The verifier, CI and the pipeline run when they can; a stall ends. A full
\* CI run is strongly fair: CI also starts runs that test nothing, and weak
\* fairness would let those alternate with the full runs for ever.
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
    /\ ev \in [Merges -> [shape : {"ok"} \cup Shapes, cur : BOOLEAN,
                          set : SUBSET Merges]]
    /\ bad \in 0..BadBudget
    /\ pile \in [Tests -> 0..MaxV]
    /\ worse \in BOOLEAN
    /\ prep \subseteq Reverts
    /\ sub \subseteq Fwd
    /\ esc \subseteq Tests
    /\ rem \in Merges \cup {None}
    /\ breach \in BOOLEAN
    /\ ivr \subseteq Tests \X Versions
    /\ stalled \in BOOLEAN
    /\ preempts \in 0..PreemptBudget
    /\ flakes \in 0..FlakeBudget
    /\ susp \subseteq Tests \X Versions
    /\ ci \in [k : {"none", "full"} \cup CIShapes, p : 0..MaxV]
    /\ passPos \in 0..MaxV
    /\ redRec \in [Tests -> Merges \cup {None}]
    /\ \A t \in Tests : cp[t].st \in {"idle", "bisect", "found", "marked"}

\* S1: a pass is credited only for its own fingerprint: every ledger pass is
\* backed by a run that really passed at that very (test, version) (never a
\* pass for another fingerprint, nor from a run that tested nothing).
PassBacked ==
    \A t \in Tests : \A v \in Versions : res[t][v] = "pass" => <<t, v>> \in ranPass

\* S1, the truth of it: a ledger pass is a version that really is green. A
\* flaky pass is a backed run and a false pass.
PassIsTrue ==
    \A t \in Tests : \A v \in 0..Ver(t) : res[t][v] = "pass" => ~RedAt(t, v)

\* A red in the ledger is a real red: a flaky red was discarded by its rerun.
RedIsReal ==
    \A t \in Tests : \A v \in 0..Ver(t) : res[t][v] = "red" => RedAt(t, v)

\* S2 on the ledger: what the gate leaves unknown per test never exceeds N.
UnknownBounded == \A t \in Tests : Unknown(t) <= N

\* S2: the changes of a test since its last sound row never exceed N (a false
\* row does not count): the bound the rule means.
ExposureBounded == \A t \in Tests : Exposure(t) <= N

\* S3: the cap on non-fixing merges onto a red test (PileCap).
PileBounded == \A t \in Tests : pile[t] <= PileCap

\* S4: no merge with accepted evidence broke a case that passed on main.
NoRegression == ~worse

\* S5: no non-fixing code merge landed on a case the ledger knows red.
NoNonFixingOnRed == ~breach

\* Which remedy won the race (reachability checks, in known_bugs: each can).
RemedyIsNotRevert == rem \notin Reverts
RemedyIsNotForward == rem \notin Fwd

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
\* refusal keeps out never lands, and TLC finds that cycle. It speaks of
\* what the model derives, L1Set, not of the scenario's own list.
L1 == \A m \in L1Set : <>(m \in MainSet)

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

\* R: every failing case the ledger knows turns green, unless its test is
\* escalated (no revert and no forward fix is admissible).
RedsResolve ==
    \A c \in Cases :
        KnownRedCase(c) ~> (~CaseRedNow(c) \/ CaseOf[c] \in esc)

\* After a revert the corrected culprit lands as a new merge with its own
\* evidence.
ConditionalLands ==
    \A m \in AfterRevert : (After[m] \subseteq MainSet) ~> (m \in MainSet)
=============================================================================
