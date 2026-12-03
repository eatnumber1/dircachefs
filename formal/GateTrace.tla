\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE GateTrace ------------------------------
(***************************************************************************)
(* Trace validation for the gate model (gate.tla): is a recorded run of    *)
(* tools/agents/bazel_gate.py a behavior of the model? The method is       *)
(* Trace.tla's (formal/README.md, "Trace validation"): one step per event, *)
(* the model's action the event stands for, constrained by what the event  *)
(* observed; the trace is valid iff some behavior matches every event, and *)
(* then TLC's search depth is the number of events plus one.               *)
(*                                                                         *)
(* A trace is the lines the gates of one test wrote to the file named by   *)
(* DCFS_BAZEL_GATE_TRACE, in the order they were written: each line has    *)
(* the gate ("s", the process id and a count) and the event ("ev"). The    *)
(* gates of the trace are the model's Sups, in the order they first        *)
(* appear; a gate's weight is its `begin` line's. The gate writes a line   *)
(* right after it took a lock and right before it lets one go, so that the *)
(* order of the lines is the order of the locks; the tests write the lines *)
(* of what no gate sees (a SIGKILL, a server).                             *)
(*                                                                         *)
(* An event is one model action, except those that are not seen apart:     *)
(* Spawn and Bind (T_Spawn); the client's exit, which the gate sees when   *)
(* child.wait() returns or a signal finds the client gone (T_Reaped,       *)
(* T_SigSwallowed). README.md, "Trace validation of the gate", has the     *)
(* events and the actions that have none. A nested gate's begin line names *)
(* its parent; a run's units are let go at its `released` line, before its *)
(* `program_exited` line.                                                  *)
(***************************************************************************)
EXTENDS gate, Json, IOUtils, Naturals, Sequences, TLC

Log == ndJsonDeserialize(IOEnv.DCFS_TRACE)
NumEvents == Len(Log)

\* The gates of the trace, in the order of their first line.
RECURSIVE IdsFrom(_, _)
IdsFrom(i, acc) ==
    IF i > Len(Log) THEN acc
    ELSE IdsFrom(i + 1,
                 IF \E j \in 1..Len(acc) : acc[j] = Log[i].s
                 THEN acc ELSE Append(acc, Log[i].s))
Ids == IdsFrom(1, <<>>)
IdxOf(id) == CHOOSE i \in 1..Len(Ids) : Ids[i] = id

\* A gate's weight: the one its begin line says (0 for a gate that has none).
WeightOf(id) ==
    IF \E i \in 1..Len(Log) : Log[i].ev = "begin" /\ Log[i].s = id
    THEN Log[CHOOSE i \in 1..Len(Log) : Log[i].ev = "begin"
                                          /\ Log[i].s = id].w
    ELSE 0
TraceWeights == [i \in 1..Len(Ids) |-> WeightOf(Ids[i])]
\* The gate that started a gate, from the `parent` field of its begin line (or
\* of its refused line: a gate that is refused writes no begin line), which is
\* the gate's own name, carried in the environment of the client or program
\* that started it, or 0.
IsStart(i, id) == Log[i].ev \in {"begin", "refused"} /\ Log[i].s = id
ParentOf(id) ==
    IF \E i \in 1..Len(Log) : IsStart(i, id) /\ "parent" \in DOMAIN Log[i]
    THEN IdxOf(Log[CHOOSE i \in 1..Len(Log) : IsStart(i, id)].parent)
    ELSE 0
TraceParents == [i \in 1..Len(Ids) |-> ParentOf(Ids[i])]
\* A gate is a run when its trace has the line of its program's exit.
TraceIsRun(s) ==
    \E i \in 1..Len(Log) : Log[i].ev = "program_exited" /\ Log[i].s = Ids[s]

\* The signals a gate may get: at most one per line.
TraceMax == Len(Log)

\* What a configuration sets with `<-`, as MCgate.tla's Yes does: the code's
\* refusal of a gate started under a held claim (RefuseUnderClaim), and, for a
\* known-bug trace, the gate before 2026-10-31 (BugAdmitWhileWaiting).
Yes == TRUE

VARIABLE l  \* the next event

traceVars == <<vars, l>>

E == Log[l]
Ev(name) == l <= NumEvents /\ E.ev = name
S == IdxOf(E.s)
Next1 == l' = l + 1
UnitName(u) == "unit-" \o ToString(u)

TraceInit == Init /\ l = 1

\* A gate started with the marker of a live holder refuses before anything
\* else (no `install`, no `begin`).
T_Refused == Ev("refused") /\ Refuse(S) /\ Next1
T_Install == Ev("install") /\ Install(S) /\ Next1
T_Begin == Ev("begin") /\ Begin(S) /\ Next1

\* The flock calls of reserve: after the one that took a lock, before the
\* one that lets go.
T_LockAdmission ==
    Ev("flock") /\ E.op = "ex" /\ E.f = "admission"
    /\ LockAdmission(S) /\ Next1
T_TryUnit ==
    Ev("flock") /\ E.op = "nb"
    /\ TryUnit(S)
    /\ E.f = UnitName(Min(Todo(S)))
    /\ E.ok = (sc'[S].got # sc[S].got)
    /\ Next1
T_Unadmit ==
    Ev("flock") /\ E.op = "un" /\ E.f = "admission"
    /\ Unadmit(S) /\ Next1
\* The scan did not reach the weight: `wait` names the units it found
\* occupied (`fs`), and is written before the threads that block in flock on
\* them start (the gate keeps what it took and admission). The gate before
\* 2026-11-01 wrote one unit (`f`), which this rejects.
T_GoWait ==
    Ev("wait") /\ "fs" \in DOMAIN E /\ GoWait(S)
    /\ {E.fs[i] : i \in DOMAIN E.fs} = {UnitName(u) : u \in sc[S].occ}
    /\ Next1
\* A thread's blocking flock returned: `flock` `ex` on a unit, written by the
\* thread right after it; the thread may be one that lost.
T_ThreadLock ==
    Ev("flock") /\ E.op = "ex" /\ E.f # "admission"
    /\ \E u \in Units : E.f = UnitName(u) /\ ThreadLock(S, u)
    /\ Next1
\* The gate took the unit a thread locked: `take`.
T_ThreadTake ==
    Ev("take") /\ \E u \in Units : E.f = UnitName(u) /\ ThreadTake(S, u)
    /\ Next1
\* A thread's lock let go of because the gate waits no more: `flock` `un` on
\* a unit (no other unlock of a unit is written: the claim's units go with
\* the close of their files).
T_ThreadDrop ==
    Ev("flock") /\ E.op = "un" /\ E.f # "admission"
    /\ \E u \in Units : E.f = UnitName(u) /\ ThreadDrop(S, u)
    /\ Next1
T_FlockFail == Ev("flock_failed") /\ FlockFail(S) /\ Next1

T_Launch == Ev("launching") /\ Launch(S) /\ Next1

\* Popen returned and `child` is bound (a signal that was handled between
\* the two has already bound it and sent: T_SigForwarded).
T_Spawn ==
    /\ Ev("spawned")
    /\ \/ pc[S] = "launching"
       \/ pc[S] = "running" /\ sg[S].n > 0
    /\ pc' = [pc EXCEPT ![S] = "running"]
    /\ sg' = [sg EXCEPT ![S].pend = BugPendingNotSent /\ @]
    /\ IF pc[S] = "launching"
       THEN /\ cl' = [cl EXCEPT ![S].c = "running"]
            /\ refs' = RefsAfterSpawn(S)
       ELSE UNCHANGED <<cl, refs>>
    /\ UNCHANGED <<adm, sc>>
    /\ Next1
T_LaunchFails == Ev("launch_failed") /\ LaunchFails(S) /\ Next1

\* child.wait() returned: the client exited, which nothing else reported.
T_Reaped ==
    /\ Ev("reaped")
    /\ pc[S] = "running" /\ cl[S].c \in {"running", "exited"}
    /\ KidsEnded(S)
    /\ pc' = [pc EXCEPT ![S] = "reaped"]
    /\ cl' = [cl EXCEPT ![S].c = "exited"]
    /\ refs' = RefsWithoutClient(S)
    /\ UNCHANGED <<adm, sc, sg>>
    /\ Next1
\* A run's units are let go before its program: the line is the same as for a
\* build's, and the next line says whether the program ran.
T_Released ==
    /\ Ev("released")
    /\ (Released(S) \/ ReturnClaim(S) \/ ReleaseForProgram(S))
    /\ Next1
T_ProgramExits == Ev("program_exited") /\ ProgramExits(S) /\ Next1
T_Exit == Ev("exit") /\ Exit(S) /\ Next1

T_SigCancel ==
    /\ Ev("signal") /\ E.where = "cancel"
    /\ (SigCancel(S) \/ SigCancelClaimed(S) \/ SigUnwinding(S))
    /\ Next1
\* A run whose build succeeded has no client to forward to: `child` is reset
\* and `launching` set before the claim is let go (pc `reaped`) and until the
\* program is bound (pc `program`, where the model has the program alive from
\* ReleaseForProgram), so the signal waits in `pending`. The model has no step
\* for the binding, so the signal is only counted.
T_SigQueue ==
    /\ Ev("signal") /\ E.where = "queued"
    /\ \/ SigQueue(S)
       \/ /\ pc[S] \in {"reaped", "program"}
          /\ (pc[S] = "program" \/ RunsProgram(S))
          /\ CanSignal(S) /\ Count(S)
          /\ UNCHANGED <<pc, refs, adm, sc, cl>>
    /\ Next1
\* forward sent the signal to the client. The signal may find `child` bound
\* before T_Spawn's line came: no line says the client exists (the model's
\* Spawn) and `child` is bound (Bind), so from "launching" this is Spawn, Bind
\* and SigChild at once.
T_SigForwarded ==
    /\ Ev("signal") /\ E.where = "forwarded"
    /\ \/ pc[S] = "running" /\ cl[S].c = "running" /\ SigChild(S)
       \/ pc[S] = "program" /\ SigChild(S)
       \/ /\ pc[S] = "launching" /\ CanSignal(S)
          /\ pc' = [pc EXCEPT ![S] = "running"]
          /\ cl' = [cl EXCEPT ![S].c = "running"]
          /\ refs' = RefsAfterSpawn(S)
          /\ sg' = [sg EXCEPT ![S].n = @ + 1,
                              ![S].pend = BugPendingNotSent /\ @]
          /\ UNCHANGED <<adm, sc>>
    /\ Next1
\* forward found the client gone (Popen.send_signal does nothing then): in
\* the window after child.wait() returned, or just before T_Reaped's line.
\* The same for a run's program, before T_ProgramExits's line: the model has
\* it alive until then, and the signal is lost.
T_SigSwallowed ==
    /\ Ev("signal") /\ E.where = "swallowed"
    /\ \/ pc[S] \in {"reaped", "released"} /\ SigChild(S)
       \/ /\ pc[S] = "program" /\ CanSignal(S)
          /\ sg' = [sg EXCEPT ![S].n = @ + 1, ![S].lost = TRUE]
          /\ UNCHANGED <<pc, refs, adm, sc, cl>>
       \/ /\ pc[S] = "running" /\ CanSignal(S)
          /\ KidsEnded(S)
          /\ cl' = [cl EXCEPT ![S].c = "exited"]
          /\ refs' = RefsWithoutClient(S)
          /\ sg' = [sg EXCEPT ![S].n = @ + 1, ![S].lost = TRUE]
          /\ UNCHANGED <<pc, adm, sc>>
    /\ Next1

\* What the tests see that no gate does.
T_Kill == Ev("killed") /\ Kill(S) /\ Next1
T_ServerStart == Ev("server_started") /\ ServerStart(S) /\ Next1
T_ServerExit == Ev("server_exited") /\ ServerExit(S) /\ Next1

TraceNext ==
    \/ T_Refused \/ T_Install \/ T_Begin \/ T_LockAdmission \/ T_TryUnit
    \/ T_Unadmit \/ T_GoWait \/ T_ThreadLock \/ T_ThreadTake \/ T_ThreadDrop
    \/ T_FlockFail \/ T_Launch \/ T_Spawn \/ T_LaunchFails \/ T_Reaped
    \/ T_Released \/ T_ProgramExits \/ T_Exit \/ T_SigCancel \/ T_SigQueue
    \/ T_SigForwarded
    \/ T_SigSwallowed \/ T_Kill \/ T_ServerStart \/ T_ServerExit
=============================================================================
