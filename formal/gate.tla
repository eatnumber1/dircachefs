\* SPDX-License-Identifier: MIT
-------------------------------- MODULE gate --------------------------------
(***************************************************************************)
(* The Bazel gate (tools/agents/bazel_gate.py, with its supervisor):       *)
(* host-wide weighted admission of Bazel clients, by flock(2) on the files *)
(* in /tmp/opencode/dcfs-bazel-slots: `admission`, which serializes        *)
(* claims, and `unit-0` to `unit-3`, one per unit of the budget.           *)
(*                                                                         *)
(* A gate invocation is a supervisor (the Python process). It installs     *)
(* signal handlers, claims its weight in units under admission, starts     *)
(* the Bazel client as a child that does not inherit the lock descriptors, *)
(* waits for it, and lets go of the claim when it exits. A claim that      *)
(* does not fit is not waited for under admission: the scan lets go of     *)
(* what it took and of admission, and blocks on the first occupied unit    *)
(* alone; once that unit is free it takes admission and scans again. The   *)
(* client may start a Bazel server that outlives it.                       *)
(*                                                                         *)
(* A gate of a `bazel run` has two phases: the build, under its claim, by  *)
(* the Bazel client; then the program, which holds no unit (the claim is   *)
(* let go between them). A program may run Bazel through the gate again:   *)
(* a nested gate (Parents) starts only in its parent's program phase, so   *)
(* it never waits for a unit its parent holds. Only a gate with nested     *)
(* gates is modelled as a run; the others are builds. BugHoldThroughProgram*)
(* is the gate that kept the units while the program ran.                  *)
(*                                                                         *)
(* The host runs what the clients of all gates do, in units of work: the  *)
(* Load. A claim is the gate's promise that the Load stays within the      *)
(* units; a client that runs without one (an unmetered command that is     *)
(* heavy, a sandbox that does not see the slots, the switch off) breaks    *)
(* it, and a client that runs while the Load exceeds the units may time    *)
(* out, which is read downstream as a red (TimedOut).                      *)
(*                                                                         *)
(* README.md, "The gate model", has the abstractions, the properties and   *)
(* the configurations. GateTrace.tla validates recorded runs of the code.  *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS
    NumUnits,    \* UNITS: the units of the budget
    Weights,     \* <<w1, ..., wn>>: the units gate i reserves (0: unmetered)
    Parents,     \* <<p1, ..., pn>>: the gate whose client starts gate i (a
                 \* nested invocation, which its parent's client waits for),
                 \* or 0; a parent is a lower number
    MaxSignals,  \* how many signals (SIGINT, SIGTERM, ...) each gate gets
    Kills,       \* a gate may be killed by SIGKILL
    Servers,     \* the client may start a server that outlives it
    FlockFails,  \* a flock call may fail (OSError)
    \* The gate before its supervisor: a claim that does not fit holds
    \* admission and what it took, and waits for the occupied units in index
    \* order (reserve's loop of blocking flocks).
    BugHoldAcrossWait,
    \* Not the code: a claim that does not fit lets go of admission but
    \* keeps the units it took while it waits.
    BugPartialAcrossWait,
    \* Not the code: the client starts with the lock descriptors (exec, or
    \* Popen without close_fds), so a server it starts keeps them.
    BugInheritFds,
    \* Not the code: a claim without admission.
    BugNoAdmission,
    \* Not the code: a unit locked shared (LOCK_SH), not exclusive.
    BugSharedLock,
    \* Not the code: a signal while the client starts raises, as it does
    \* before the client exists (the handler's `launching` flag is the fix).
    BugCancelWhileLaunching,
    \* Not the code: a signal while the client starts is dropped, not
    \* queued (`pending`).
    BugDropSignalWhileLaunching,
    \* Not the code: a scan that did not reach the weight starts the client
    \* with what it has (the `len(held) != units` check gone).
    BugAcceptShortClaim,
    \* Not the code: the signals queued while the client starts are never
    \* sent (the loop over `pending` gone).
    BugPendingNotSent,
    \* Not the code: a run keeps its units while its program runs, so a
    \* nested gate (Parents) starts while the client holds the claim.
    BugHoldThroughProgram,
    \* Not the code: the switch DCFS_BAZEL_GATE (gating_enabled) was deleted
    \* (F214); this records what it was: the client started with no claim
    \* and no cap (`os.execvp`).
    BugDisabled,
    \* Not the code: a run whose client is its program (BugHoldThroughProgram)
    \* holds Bazel's output-base lock while the program runs, so a nested
    \* client of the same workspace cannot start (the `bazel query` of
    \* test_first_tool).
    BugRunHoldsOutputBase

ASSUME /\ NumUnits \in Nat \ {0}
       /\ Weights \in Seq(0..NumUnits)
       /\ Len(Weights) > 0
       /\ Parents \in Seq(0..Len(Weights))
       /\ Len(Parents) = Len(Weights)
       /\ \A i \in 1..Len(Parents) : Parents[i] < i
       /\ MaxSignals \in Nat
       /\ \A c \in {Kills, Servers, FlockFails, BugHoldAcrossWait,
                    BugPartialAcrossWait, BugInheritFds, BugNoAdmission,
                    BugSharedLock, BugCancelWhileLaunching,
                    BugDropSignalWhileLaunching, BugAcceptShortClaim,
                    BugPendingNotSent,
                    BugHoldThroughProgram, BugDisabled,
                    BugRunHoldsOutputBase} : c \in BOOLEAN

Sups == 1..Len(Weights)

\* What a configuration may override (`Costs <- C22`); the defaults are the
\* gate as designed. Costs[s]: the units of work gate s's client does on the
\* host (the weight when the gate prices it right). Steps[s]: how many Bazel
\* clients s's supervisor runs one after another under its claim (the
\* pre-merge command runs the presubmit tier, then the coverage step).
\* Afters[s]: a gate that must have ended before s starts (a wrapper that
\* runs Bazel through the gate twice in turn), or 0. Domains[s]: the slots
\* directory s sees (1: the host's; a sandbox with a /tmp of its own sees
\* another, whose files are not the host's).
Costs == Weights
Steps == [s \in Sups |-> 1]
Afters == [s \in Sups |-> 0]
Domains == [s \in Sups |-> 1]
\* Whether the model keeps the timeouts a Load above the units may cause. A
\* configuration that checks neither LoadWithinCapacity nor NoOverloadTimeout
\* (with SIGKILL, whose overload is a limit of its own) turns it off, so that
\* its states are not doubled by a flag nobody reads.
Timeouts == TRUE

ASSUME /\ \A s \in Sups : /\ Costs[s] \in Nat
                           /\ Steps[s] \in Nat \ {0}
                           /\ Afters[s] \in 0..(s - 1)
                           /\ Domains[s] \in Sups

\* The slots directories the gates see.
Dirs == {Domains[s] : s \in Sups}
Dir(s) == Domains[s]

Units == 0..(NumUnits - 1)
None == 0   \* no gate (Sups start at 1)
Roles == {"sup", "cli", "srv"}

\* A gate's life. "new": before reserve; "admit": about to take admission
\* (blocked on it, if another gate holds it); "scan": holding admission, its
\* nonblocking scan and what follows; "oldwait": BugHoldAcrossWait's
\* blocking loop; "waiting": blocked on one occupied unit, holding nothing;
\* "woken": holding that unit for one step; "claimed": the claim is whole
\* and the client not started; "launching": `launching = True`, the client
\* not yet created; "spawned": the client exists and `child` is not yet
\* bound; "running": `child` is bound; "reaped": child.wait() has returned;
\* "program": a run's build has ended and its units are let go, and its
\* program runs; "unwinding": an exception is leaving reserve's body;
\* "released": the claim is let go, the handlers not yet restored. "done": it
\* returned the client's status; "aborted": it returned without a client's
\* status (a signal before the client, a failed launch, a failed flock);
\* "dead": SIGKILL.
Finals == {"done", "aborted", "dead"}
Pcs == {"new", "admit", "scan", "oldwait", "waiting", "woken", "claimed",
        "launching", "spawned", "running", "reaped", "program",
        "unwinding", "released"} \cup Finals

VARIABLES
    pc,    \* each gate's step
    refs,  \* refs[s][u]: the processes (Roles) of gate s that hold the open
           \* file description of s's unit-u file that has the flock on it;
           \* {} if s has no flock on u
    adm,   \* adm[d]: the gate holding admission of slots directory d, or None
    sc,    \* each gate's scan: idx (the next unit), got (units locked),
           \* occ (units found locked by another), tgt (the unit it waits on)
    cl,    \* each gate's client c ("none", "running", "exited") and server
           \* sv ("none", "up", "gone"); more (clients after the first that
           \* its supervisor started under the claim), skip (a signal was
           \* lost when the latest of them started), timedOut (the client ran
           \* while the Load exceeded the units, and read as a red)
    sg     \* each gate's signal state: inst (handlers installed), pend (a
           \* signal queued for the client), lost (a signal was not acted
           \* on), n (signals so far)

vars == <<pc, refs, adm, sc, cl, sg>>

TypeOK ==
    /\ pc \in [Sups -> Pcs]
    /\ refs \in [Sups -> [Units -> SUBSET Roles]]
    /\ adm \in [Dirs -> Sups \cup {None}]
    /\ sc \in [Sups -> [idx : 0..NumUnits, got : SUBSET Units,
                        occ : SUBSET Units, tgt : Units]]
    /\ \A s \in Sups : cl[s] \in [c : {"none", "running", "exited"},
                                  sv : {"none", "up", "gone"},
                                  more : 0..Steps[s], skip : BOOLEAN,
                                  timedOut : BOOLEAN]
    /\ sg \in [Sups -> [inst : BOOLEAN, pend : BOOLEAN, lost : BOOLEAN,
                        n : 0..MaxSignals]]

\* The units gate s claims: none with the switch off (BugDisabled).
Weight(s) == IF BugDisabled THEN 0 ELSE Weights[s]
Cost(s) == Costs[s]
\* The gates started by s's client, which it waits for.
Kids(s) == {t \in Sups : Parents[t] = s}
\* A gate with nested gates is a `bazel run`: its client builds, and its
\* program starts the nested gates. (GateTrace.tla overrides IsRun: a gate
\* whose trace has a program line is a run, nested or not.) It lets go of its
\* units between the two (BugHoldThroughProgram: it does not, and the client
\* is the program).
IsRun(s) == Kids(s) # {}
RunsProgram(s) == IsRun(s) /\ ~BugHoldThroughProgram
\* A gate is started by its parent's program (or, under
\* BugHoldThroughProgram, its parent's client), which runs then.
ParentRuns(s) == /\ IF Afters[s] = 0 THEN TRUE
                      ELSE pc[Afters[s]] \in Finals
                 /\ IF Parents[s] = 0 THEN TRUE
                    ELSE IF RunsProgram(Parents[s])
                         THEN pc[Parents[s]] = "program"
                         ELSE cl[Parents[s]].c = "running"
\* The gates a gate started have ended, or it started none (a run's build
\* starts none).
KidsEnded(s) == RunsProgram(s) \/ \A t \in Kids(s) : pc[t] \in Finals
\* A gate its parent never started: the parent ended without. A parent
\* whose client ran and exited counts: a run's program starts its gates
\* after the client is gone, so "none" would miss a run that ended first.
NeverStarts(s) ==
    IF Parents[s] = 0 THEN FALSE
    ELSE /\ pc[s] = "new"
         /\ cl[Parents[s]].c # "running" /\ pc[Parents[s]] \in Finals
Min(S) == CHOOSE x \in S : \A y \in S : x <= y

\* No gate that sees the slots directory gate s sees has a file description
\* of unit u with the flock. A gate in another directory has its own files.
Free(s, u) == \A t \in Sups : Dir(t) = Dir(s) => refs[t][u] = {}
\* The units gate s has a flock on, and those its own process holds.
Holds(s) == {u \in Units : refs[s][u] # {}}
Mine(s) == {u \in Units : "sup" \in refs[s][u]}

\* The scan loop has ended: every unit was tried, or the weight is reached
\* (the loop's break).
Finished(s) == sc[s].idx = NumUnits \/ Cardinality(sc[s].got) = Weight(s)

\* The scan has the claim `len(held) == units` (BugAcceptShortClaim: any).
Whole(s) == Cardinality(sc[s].got) = Weight(s) \/ BugAcceptShortClaim

\* The process ends, or its descriptors close: its flocks go unless a child
\* holds the same file description, and admission goes if it held it.
ExitSup(s) ==
    /\ refs' = [refs EXCEPT ![s] = [u \in Units |-> @[u] \ {"sup"}]]
    /\ adm' = [adm EXCEPT ![Dir(s)] = IF @ = s THEN None ELSE @]

\* The client's descriptors close.
RefsWithoutClient(s) ==
    [refs EXCEPT ![s] = [u \in Units |-> @[u] \ {"cli"}]]

\* The client starts: it has the descriptors its gate holds, under
\* BugInheritFds.
RefsAfterSpawn(s) ==
    IF BugInheritFds
    THEN [refs EXCEPT ![s] = [u \in Units |->
            IF @[u] = {} THEN {} ELSE @[u] \cup {"cli"}]]
    ELSE refs

-----------------------------------------------------------------------------
(* The supervisor (tools/agents/bazel_gate.py: main and reserve). *)

\* main: the four handlers are installed, before admission.
Install(s) ==
    /\ pc[s] = "new" /\ ~sg[s].inst /\ ParentRuns(s)
    /\ sg' = [sg EXCEPT ![s].inst = TRUE]
    /\ UNCHANGED <<pc, refs, adm, sc, cl>>

\* reserve is entered. A weight of 0 yields at once (units == 0).
Begin(s) ==
    /\ pc[s] = "new" /\ ParentRuns(s)
    /\ pc' = [pc EXCEPT ![s] = IF Weight(s) = 0 THEN "claimed" ELSE "admit"]
    /\ UNCHANGED <<refs, adm, sc, cl, sg>>

\* claim(): flock(admission, LOCK_EX), which blocks while another gate has
\* it.
LockAdmission(s) ==
    /\ pc[s] = "admit"
    /\ (adm[Dir(s)] = None \/ BugNoAdmission)
    /\ adm' = IF BugNoAdmission THEN adm ELSE [adm EXCEPT ![Dir(s)] = s]
    /\ pc' = [pc EXCEPT ![s] = "scan"]
    /\ sc' = [sc EXCEPT ![s] = [idx |-> 0, got |-> {}, occ |-> {}, tgt |-> 0]]
    /\ UNCHANGED <<refs, cl, sg>>

\* One iteration of the scan: flock(unit, LOCK_EX | LOCK_NB). A unit that is
\* not free is occupied (BlockingIOError).
TryUnit(s) ==
    /\ pc[s] = "scan" /\ ~Finished(s)
    /\ LET u == sc[s].idx IN
         IF Free(s, u) \/ BugSharedLock
         THEN /\ refs' = [refs EXCEPT ![s][u] = {"sup"}]
              /\ sc' = [sc EXCEPT ![s].idx = @ + 1, ![s].got = @ \cup {u}]
         ELSE /\ sc' = [sc EXCEPT ![s].idx = @ + 1, ![s].occ = @ \cup {u}]
              /\ UNCHANGED refs
    /\ UNCHANGED <<pc, adm, cl, sg>>

\* A scan that did not reach the weight unlocks what it took, one flock
\* each (`for fd in held: flock(fd, LOCK_UN)`).
ReleasePartial(s) ==
    /\ pc[s] = "scan" /\ Finished(s)
    /\ Cardinality(sc[s].got) < Weight(s) /\ sc[s].got # {}
    /\ ~BugHoldAcrossWait /\ ~BugPartialAcrossWait /\ ~BugAcceptShortClaim
    /\ LET u == Min(sc[s].got) IN
         /\ refs' = [refs EXCEPT ![s][u] = {}]
         /\ sc' = [sc EXCEPT ![s].got = @ \ {u}]
    /\ UNCHANGED <<pc, adm, cl, sg>>

\* BugHoldAcrossWait: the gate before its supervisor blocked on each occupied unit
\* in index order, holding admission and what it had, until it had the
\* weight.
GoOldWait(s) ==
    /\ pc[s] = "scan" /\ Finished(s) /\ BugHoldAcrossWait
    /\ Cardinality(sc[s].got) < Weight(s)
    /\ pc' = [pc EXCEPT ![s] = "oldwait"]
    /\ UNCHANGED <<refs, adm, sc, cl, sg>>

OldAcquire(s) ==
    /\ pc[s] = "oldwait"
    /\ Cardinality(sc[s].got) < Weight(s)
    /\ LET u == Min(sc[s].occ \ sc[s].got) IN
         /\ Free(s, u)
         /\ refs' = [refs EXCEPT ![s][u] = {"sup"}]
         /\ sc' = [sc EXCEPT ![s].got = @ \cup {u}]
    /\ UNCHANGED <<pc, adm, cl, sg>>

\* The scan is over: flock(admission, LOCK_UN) in claim()'s `finally`. A
\* whole claim is returned; otherwise the gate goes on to block on the
\* lowest occupied unit (wait_for_unit's `occupied[0]`), holding nothing.
\* BugPartialAcrossWait keeps the units taken; BugHoldAcrossWait never gets
\* here with less than the weight.
Unadmit(s) ==
    /\ pc[s] \in {"scan", "oldwait"} /\ Finished(s)
    /\ \/ Whole(s)
       \/ pc[s] = "scan" /\ ~BugHoldAcrossWait
          /\ (sc[s].got = {} \/ BugPartialAcrossWait)
    /\ adm' = [adm EXCEPT ![Dir(s)] = IF @ = s THEN None ELSE @]
    /\ IF Whole(s)
       THEN pc' = [pc EXCEPT ![s] = "claimed"] /\ UNCHANGED sc
       ELSE /\ pc' = [pc EXCEPT ![s] = "waiting"]
            /\ sc' = [sc EXCEPT ![s].tgt = Min(sc[s].occ)]
    /\ UNCHANGED <<refs, cl, sg>>

\* wait_for_unit: flock(unit, LOCK_EX) returns once no one has the unit.
\* The gate holds it, for one step.
WakeLock(s) ==
    /\ pc[s] = "waiting" /\ Free(s, sc[s].tgt)
    /\ refs' = [refs EXCEPT ![s][sc[s].tgt] = {"sup"}]
    /\ pc' = [pc EXCEPT ![s] = "woken"]
    /\ UNCHANGED <<adm, sc, cl, sg>>

\* ... and unlocks it, and claims again from admission.
WakeUnlock(s) ==
    /\ pc[s] = "woken"
    /\ refs' = [refs EXCEPT ![s][sc[s].tgt] = {}]
    /\ pc' = [pc EXCEPT ![s] = "admit"]
    /\ UNCHANGED <<adm, sc, cl, sg>>

\* reserve yielded; main sets `launching = True`.
Launch(s) ==
    /\ pc[s] = "claimed"
    /\ pc' = [pc EXCEPT ![s] = "launching"]
    /\ UNCHANGED <<refs, adm, sc, cl, sg>>

\* A nested client blocks in Bazel's startup, after it was started, until its
\* parent's run lets go of Bazel's output-base lock (BugRunHoldsOutputBase:
\* the parent's client, which is its program, holds it for as long as it
\* runs): it never exits, and the program waits for it.
OutputBaseHeld(s) ==
    /\ BugRunHoldsOutputBase /\ Parents[s] # 0
    /\ cl[Parents[s]].c = "running"

\* subprocess.Popen returns (close_fds=True: the client has no lock
\* descriptor; BugInheritFds: it has all the gate holds).
Spawn(s) ==
    /\ pc[s] = "launching"
    /\ pc' = [pc EXCEPT ![s] = "spawned"]
    /\ cl' = [cl EXCEPT ![s].c = "running"]
    /\ refs' = RefsAfterSpawn(s)
    /\ UNCHANGED <<adm, sc, sg>>

\* `with Popen(...) as child` binds `child`; main sends the queued signals.
Bind(s) ==
    /\ pc[s] = "spawned"
    /\ pc' = [pc EXCEPT ![s] = "running"]
    /\ sg' = [sg EXCEPT ![s].pend = BugPendingNotSent /\ @]
    /\ UNCHANGED <<refs, adm, sc, cl>>

\* Popen or client_args raised (an OSError, a ValueError): the exception
\* leaves reserve's body.
LaunchFails(s) ==
    /\ pc[s] = "launching"
    /\ pc' = [pc EXCEPT ![s] = "unwinding"]
    /\ UNCHANGED <<refs, adm, sc, cl, sg>>

\* reserve's body ends at once, with no client: a library use (the tests
\* call reserve itself); main never does.
ReturnClaim(s) ==
    /\ pc[s] = "claimed"
    /\ pc' = [pc EXCEPT ![s] = "released"]
    /\ ExitSup(s)
    /\ UNCHANGED <<sc, cl, sg>>

\* child.wait() returns, the client having exited.
Reaped(s) ==
    /\ pc[s] = "running" /\ cl[s].c = "exited"
    /\ pc' = [pc EXCEPT ![s] = "reaped"]
    /\ UNCHANGED <<refs, adm, sc, cl, sg>>

\* A supervisor that runs more than one Bazel client under its claim (the
\* pre-merge command: the presubmit tier, then the coverage step in the same
\* `with reserve(...)`) starts the next after the previous exited. `child`
\* still names the exited client until then, so a signal in between finds it
\* gone and is lost (`swallowed`): skip records that the next client started
\* anyway. A client that failed ends the gate (Released instead).
NextClient(s) ==
    /\ pc[s] = "reaped" /\ ~RunsProgram(s)
    /\ cl[s].more < Steps[s] - 1
    /\ pc' = [pc EXCEPT ![s] = "running"]
    /\ cl' = [cl EXCEPT ![s].c = "running", ![s].more = @ + 1,
                        ![s].skip = @ \/ sg[s].lost]
    /\ sg' = [sg EXCEPT ![s].lost = FALSE]
    /\ refs' = RefsAfterSpawn(s)
    /\ UNCHANGED <<adm, sc>>

\* A run whose build succeeded lets go of its units and runs its program,
\* which holds none. (A build that failed runs no program: Released.)
ReleaseForProgram(s) ==
    /\ pc[s] = "reaped" /\ RunsProgram(s)
    /\ pc' = [pc EXCEPT ![s] = "program"]
    /\ ExitSup(s)
    /\ UNCHANGED <<sc, cl, sg>>

\* The program exits, its nested gates having ended.
ProgramExits(s) ==
    /\ pc[s] = "program"
    /\ \A t \in Kids(s) : pc[t] \in Finals
    /\ pc' = [pc EXCEPT ![s] = "released"]
    /\ UNCHANGED <<refs, adm, sc, cl, sg>>

\* reserve's body ends (normally, or by the exception): the file objects
\* close, and the claim goes.
Released(s) ==
    /\ pc[s] \in {"reaped", "unwinding"}
    /\ pc' = [pc EXCEPT ![s] = IF pc[s] = "reaped" THEN "released"
                                ELSE "aborted"]
    /\ ExitSup(s)
    /\ UNCHANGED <<sc, cl, sg>>

\* The handlers are restored and main returns the client's status.
Exit(s) ==
    /\ pc[s] = "released"
    /\ pc' = [pc EXCEPT ![s] = "done"]
    /\ UNCHANGED <<refs, adm, sc, cl, sg>>

-----------------------------------------------------------------------------
(* The client and the server it leaves behind. *)

\* The client exits. Its descriptors close.
ClientExit(s) ==
    /\ cl[s].c = "running" /\ ~OutputBaseHeld(s)
    /\ KidsEnded(s)
    /\ cl' = [cl EXCEPT ![s].c = "exited"]
    /\ refs' = RefsWithoutClient(s)
    /\ UNCHANGED <<pc, adm, sc, sg>>

\* The client starts a server (a fork that outlives it) that has whatever
\* descriptors the client has.
ServerStart(s) ==
    /\ Servers /\ cl[s].c = "running" /\ cl[s].sv = "none"
    /\ cl' = [cl EXCEPT ![s].sv = "up"]
    /\ refs' = [refs EXCEPT ![s] = [u \in Units |->
                 IF "cli" \in @[u] THEN @[u] \cup {"srv"} ELSE @[u]]]
    /\ UNCHANGED <<pc, adm, sc, sg>>

ServerExit(s) ==
    /\ cl[s].sv = "up"
    /\ cl' = [cl EXCEPT ![s].sv = "gone"]
    /\ refs' = [refs EXCEPT ![s] = [u \in Units |-> @[u] \ {"srv"}]]
    /\ UNCHANGED <<pc, adm, sc, sg>>

-----------------------------------------------------------------------------
(* Signals (forward in main) and SIGKILL. *)

CanSignal(s) == sg[s].inst /\ sg[s].n < MaxSignals
Count(s) == sg' = [sg EXCEPT ![s].n = @ + 1]

\* Neither `child` nor `launching`: the handler raises AdmissionCancelled
\* where the gate is, and the exception closes what it holds.
SigCancel(s) ==
    /\ CanSignal(s)
    /\ pc[s] \in {"admit", "scan", "oldwait", "waiting", "woken"}
    /\ pc' = [pc EXCEPT ![s] = "aborted"]
    /\ ExitSup(s)
    /\ Count(s)
    /\ UNCHANGED <<sc, cl>>

\* The claim is whole and `launching` not yet set: the exception leaves
\* reserve's body, which closes the claim.
SigCancelClaimed(s) ==
    /\ CanSignal(s)
    /\ (pc[s] = "claimed" \/ (BugCancelWhileLaunching /\ pc[s] = "spawned"))
    /\ pc' = [pc EXCEPT ![s] = "unwinding"]
    /\ Count(s)
    /\ UNCHANGED <<refs, adm, sc, cl>>

\* `launching` is set and `child` is not: the signal waits in `pending`.
SigQueue(s) ==
    /\ CanSignal(s)
    /\ pc[s] \in {"launching", "spawned"}
    /\ ~(BugCancelWhileLaunching /\ pc[s] = "spawned")
    /\ sg' = [sg EXCEPT ![s].n = @ + 1,
                        ![s].pend = ~BugDropSignalWhileLaunching,
                        ![s].lost = @ \/ BugDropSignalWhileLaunching]
    /\ UNCHANGED <<pc, refs, adm, sc, cl>>

\* The handler raises again in a gate that is already unwinding.
SigUnwinding(s) ==
    /\ CanSignal(s)
    /\ pc[s] = "unwinding"
    /\ Count(s)
    /\ UNCHANGED <<pc, refs, adm, sc, cl>>

\* `child` is bound: send_signal. Popen.send_signal does nothing once the
\* client has exited, so the signal is lost. After child.wait() returned
\* (the client is gone) up to the handlers' restoration, the same. In a
\* run's program phase `child` is the program, which is alive: the signal
\* reaches it.
SigChild(s) ==
    /\ CanSignal(s)
    /\ pc[s] \in {"running", "reaped", "program", "released"}
    /\ sg' = [sg EXCEPT ![s].n = @ + 1,
                        ![s].lost = @ \/ (cl[s].c # "running"
                                          /\ pc[s] # "program")]
    /\ UNCHANGED <<pc, refs, adm, sc, cl>>

\* SIGKILL: the process dies and the kernel closes its descriptors. A
\* client keeps running.
Kill(s) ==
    /\ Kills /\ pc[s] \notin Finals
    /\ pc' = [pc EXCEPT ![s] = "dead"]
    /\ ExitSup(s)
    /\ UNCHANGED <<sc, cl, sg>>

\* The units of work the clients running now do on the host: what the gate is
\* there to keep within the units (a client does the work of Costs[s], which
\* the claim of Weight(s) is meant to cover).
RECURSIVE SumCosts(_)
SumCosts(S) ==
    IF S = {} THEN 0
    ELSE LET x == CHOOSE x \in S : TRUE IN Cost(x) + SumCosts(S \ {x})
Load == SumCosts({s \in Sups : cl[s].c = "running"})

\* A running client may time out while the host does more than its units of
\* work (a test timeout from load, not a failure of the test); the timeout is
\* read downstream as a red. The environment's step, never one the gate
\* takes: no fairness.
Timeout(s) ==
    /\ Timeouts /\ cl[s].c = "running" /\ ~cl[s].timedOut
    /\ Load > NumUnits
    /\ cl' = [cl EXCEPT ![s].timedOut = TRUE]
    /\ UNCHANGED <<pc, refs, adm, sc, sg>>

\* flock raises OSError in a blocking call or a scan.
FlockFail(s) ==
    /\ FlockFails
    /\ pc[s] \in {"admit", "scan", "oldwait", "waiting", "woken"}
    /\ pc' = [pc EXCEPT ![s] = "aborted"]
    /\ ExitSup(s)
    /\ UNCHANGED <<sc, cl, sg>>

-----------------------------------------------------------------------------

Init ==
    /\ pc = [s \in Sups |-> "new"]
    /\ refs = [s \in Sups |-> [u \in Units |-> {}]]
    /\ adm = [d \in Dirs |-> None]
    /\ sc = [s \in Sups |-> [idx |-> 0, got |-> {}, occ |-> {}, tgt |-> 0]]
    /\ cl = [s \in Sups |-> [c |-> "none", sv |-> "none", more |-> 0,
                             skip |-> FALSE, timedOut |-> FALSE]]
    /\ sg = [s \in Sups |-> [inst |-> FALSE, pend |-> FALSE, lost |-> FALSE,
                             n |-> 0]]

\* What a gate does on its own, and what the others and the kernel do.
Step(s) ==
    \/ Install(s) \/ Begin(s) \/ LockAdmission(s) \/ TryUnit(s)
    \/ ReleasePartial(s) \/ GoOldWait(s) \/ OldAcquire(s) \/ Unadmit(s)
    \/ WakeLock(s) \/ WakeUnlock(s) \/ Launch(s) \/ Spawn(s) \/ Bind(s)
    \/ LaunchFails(s) \/ ReturnClaim(s) \/ Reaped(s) \/ NextClient(s)
    \/ ReleaseForProgram(s)
    \/ ProgramExits(s) \/ Released(s) \/ Exit(s)
Outside(s) ==
    \/ ClientExit(s) \/ ServerStart(s) \/ ServerExit(s)
    \/ SigCancel(s) \/ SigCancelClaimed(s) \/ SigQueue(s)
    \/ SigUnwinding(s) \/ SigChild(s) \/ Kill(s) \/ FlockFail(s)
    \/ Timeout(s)

Next == \E s \in Sups : Step(s) \/ Outside(s)

\* Every gate is over, and its client and server have exited. The state
\* repeats, so that TLC's deadlock check finds only a gate that is stuck.
Terminating ==
    /\ \A s \in Sups : (pc[s] \in Finals \/ NeverStarts(s))
                       /\ cl[s].c # "running" /\ cl[s].sv # "up"
    /\ UNCHANGED vars

Spec == Init /\ [][Next \/ Terminating]_vars

\* Each gate takes the steps it can, and a client exits: a signal, a kill,
\* a failed flock and a server's start or exit may never come.
FairSpec ==
    /\ Spec
    /\ \A s \in Sups : WF_vars(Step(s))
    /\ \A s \in Sups : WF_vars(ClientExit(s))

-----------------------------------------------------------------------------
(* Properties (README.md, "The gate model"). *)

\* No unit of a slots directory is held by two claimants (the sandbox's files
\* are not the host's: its gates are another directory's claimants).
UnitsExclusive ==
    \A d \in Dirs, u \in Units :
        Cardinality({s \in Sups : Dir(s) = d /\ refs[s][u] # {}}) <= 1

\* A unit is locked only by a gate that is running and holds its own
\* descriptor of it; a gate that has returned (or was cancelled) leaves
\* none, so no unit is leaked to a client or server it started. Not for a
\* gate that was killed: ClaimReleasedOnDeath.
NoLeakedUnit ==
    \A s \in Sups, u \in Units :
        refs[s][u] # {} =>
            /\ "sup" \in refs[s][u]
            /\ pc[s] \notin {"done", "aborted", "released"}

\* A gate that was killed holds nothing (its client may be running).
ClaimReleasedOnDeath ==
    \A s \in Sups : pc[s] = "dead" => Holds(s) = {}

\* No gate blocks on a unit while it holds admission.
WaiterReleasesAdmission ==
    \A s \in Sups :
        pc[s] \in {"waiting", "woken", "oldwait"} => adm[Dir(s)] # s

\* ... or while it holds units it took (the one it waits on, for a step,
\* apart).
WaiterHoldsNoUnits ==
    \A s \in Sups :
        /\ pc[s] = "waiting" => Holds(s) = {}
        /\ pc[s] = "oldwait" => sc[s].got = {}
        /\ pc[s] = "woken" => Holds(s) = {sc[s].tgt}

\* A gate past admission has its whole weight, and no more.
ClaimIsWhole ==
    \A s \in Sups :
        pc[s] \in {"claimed", "launching", "spawned", "running", "reaped",
                   "unwinding"} => Cardinality(Holds(s)) = Weight(s)

\* A client runs only under its gate's claim, unless the gate was killed.
ClientRunsUnderClaim ==
    \A s \in Sups : cl[s].c = "running" /\ pc[s] # "dead" =>
        Cardinality(Mine(s)) = Weight(s)

\* A program runs under no claim: its run let go of the units first.
ProgramHoldsNothing ==
    \A s \in Sups : pc[s] = "program" => Holds(s) = {}

\* A signal is lost (not forwarded to the client) only once there is no
\* client to forward it to.
NoSignalLostWhileClientRuns ==
    \A s \in Sups : sg[s].lost => cl[s].c # "running"

\* A signal that waits for the client is sent once it is bound.
QueuedSignalsSent ==
    \A s \in Sups : pc[s] \in {"running", "reaped", "program", "released"}
                    => ~sg[s].pend

\* P1, the admitted work: the units held, by every gate of every slots
\* directory, never exceed the units of the budget.
RECURSIVE SumHeld(_)
SumHeld(S) ==
    IF S = {} THEN 0
    ELSE LET x == CHOOSE x \in S : TRUE
         IN Cardinality(Holds(x)) + SumHeld(S \ {x})
AdmittedWithinCapacity == SumHeld(Sups) <= NumUnits

\* P1, the work done: the clients running now do no more than the units of
\* work. What the claims cover; a client with no claim (BugDisabled, a gate
\* priced at 0 that is heavy, a gate in a sandbox that does not see the slots,
\* a client of a killed gate) is not covered.
LoadWithinCapacity == Load <= NumUnits

\* No client times out from load, so no red is a timeout.
NoOverloadTimeout == \A s \in Sups : ~cl[s].timedOut

\* A signal that reached a supervisor between two of its clients is not
\* dropped: the next client does not start as if it had not come.
NoSignalDroppedBeforeNextClient == \A s \in Sups : ~cl[s].skip

\* Every gate ends: no deadlock, no unit kept by a client for ever.
EveryGateEnds == \A s \in Sups : <>(pc[s] \in Finals \/ NeverStarts(s))

\* What SIGKILL leaves open (a limitation, README.md): a client without a
\* claim.
ClientAlwaysClaimed ==
    \A s \in Sups : cl[s].c = "running" => Cardinality(Mine(s)) = Weight(s)
=============================================================================
