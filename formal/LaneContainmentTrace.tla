\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE LaneContainmentTrace ------------------------
(***************************************************************************)
(* Trace validation for the lane-containment model                         *)
(* (lane_containment.tla): is a recorded run of a lane, its launcher and    *)
(* its foreman a behavior of the model? The method is Trace.tla's           *)
(* (formal/README.md, "Trace validation"): each line selects one action of  *)
(* the model's Next, constrained by the observation `last'` the model       *)
(* writes for it; no action is new or changed. The trace is valid iff some  *)
(* behavior consumes every line, and then TLC's search depth is the number  *)
(* of lines plus one. README-lane-containment.md, "Trace validation", has   *)
(* the events; docs/plan/notes/lane-containment-model-2026-10-30.md, 11,    *)
(* maps them to lane_acceptance's checks.                                  *)
(*                                                                         *)
(* A trace is the lines "DCFS-LANE <trace> <json>" of one <trace>. An event *)
(* the kernel or the foreman takes unobserved is not allowed: every step of *)
(* the model is a line, the PID namespace's teardown included (`exit`).     *)
(* The model's invariants are checked in every state, so a trace that is a  *)
(* behavior but breaks one is an error TLC names, not a rejection.          *)
(***************************************************************************)
EXTENDS lane_containment, Json, IOUtils, TLC

Log == ndJsonDeserialize(IOEnv.DCFS_TRACE)
NumEvents == Len(Log)
Has(e, f) == f \in DOMAIN e

\* The fields each event must carry besides `ev`; a line without them, or
\* with another `ev`, is no event.
Schema == [
    launch |-> {"declared", "made"}, exec |-> {"p", "res"},
    read |-> {"p", "res"}, write |-> {"by", "p", "res"},
    spawn |-> {"par", "c", "sess"}, exit |-> {"p", "why"},
    crash |-> {"p"}, stop_requested |-> {}, kill_begin |-> {},
    kill |-> {"targets"}, done |-> {}, fm_crash |-> {}, fm_restart |-> {},
    check_begin |-> {"scratch"}, check_result |-> {"res"},
    gate_slot |-> {"res"}, guest |-> {"res"},
    submit |-> {"kind"}, runner_take |-> {"valid"}, runner_refuse |-> {},
    runner_check |-> {"res"}, runner_fetch |-> {},
    runner_gate |-> {"res"}, runner_publish |-> {}, runner_keep_fetch |-> {},
    runner_merge |-> {}, runner_keep_ref |-> {},
    runner_answer |-> {"v"}, runner_crash |-> {}, runner_restart |-> {},
    dispatch |-> {"caller", "lane"}, job_answer |-> {"caller", "res"}]

\* The bound of the model's counters is the trace's own length.
TraceMax == NumEvents

VARIABLE l    \* the next line

E == Log[l]
Ev(name) ==
    /\ l <= NumEvents
    /\ Has(E, "ev") /\ E.ev = name
    /\ Schema[name] \subseteq DOMAIN E
Advance == l' = l + 1

TraceInit == Init /\ l = 1

(***************************************************************************)
(* The launch: the configuration and the mounts made are the trace's own,   *)
(* and the model must say the same (Declared, and Made = ExtraMade \o       *)
(* Declared): a bind that no declaration names, or a declaration that is    *)
(* not the design's, is rejected here.                                     *)
(***************************************************************************)
T_Launch ==
    /\ Ev("launch")
    /\ E.declared = Declared /\ E.made = ExtraMade \o Declared
    \* The devices the caller listed (--devices), when the line names them.
    /\ Has(E, "devices") =>
        {E.devices[i] : i \in 1..Len(E.devices)} = Listed
    /\ Launch /\ Advance

(***************************************************************************)
(* The worker.                                                              *)
(***************************************************************************)
T_Access(ev) ==
    /\ Ev(ev) /\ E.p \in Paths
    /\ Access(ev, E.p) /\ last' = <<ev, E.p, E.res>>
    /\ Advance

T_GateSlot ==
    /\ Ev("gate_slot")
    /\ GateSlot /\ last' = <<"gate_slot", E.res>>
    /\ Advance

T_Guest ==
    /\ Ev("guest") /\ Guest /\ last' = <<"guest", E.res>> /\ Advance

T_Write ==
    /\ Ev("write") /\ E.by \in {"worker", "bazel", "check"} /\ E.p \in Paths
    /\ Write(E.by, E.p) /\ last' = <<"write", E.by, E.p, E.res>>
    /\ Advance

T_Spawn ==
    /\ Ev("spawn")
    /\ \E s \in {"lane", "own"} : Spawn(E.par, E.c, s)
    /\ last' = <<"spawn", E.par, E.c, E.sess>>
    /\ Advance

T_CheckBegin ==
    /\ Ev("check_begin") /\ E.scratch \in ScratchDirs
    /\ CheckBegin(E.scratch) /\ Advance

T_CheckResult ==
    /\ Ev("check_result") /\ E.res \in {"pass", "fail"}
    /\ CheckEnd(E.res) /\ Advance

(***************************************************************************)
(* Ends, and the kernel's teardown: an `exit` line is the model action     *)
(* whose observation is its process and reason.                            *)
(***************************************************************************)
T_Exit ==
    /\ Ev("exit")
    /\ (WorkerExits \/ InitExits \/ (\E q \in NsOthers : q = E.p /\ NsZap(q))
        \/ InitReaped \/ MonitorExits)
    /\ last' = <<"exit", E.p, E.why>>
    /\ Advance

(***************************************************************************)
(* A pidfd's report of a death the `kill` already caused: FmKillSend       *)
(* ends its targets at once, so the report is no model step. It names      *)
(* a process the last `kill` signalled and not yet reported (the rest      *)
(* of `last`'s targets) and leaves the model's state as it is; any         *)
(* other `why = kill` is rejected.                                         *)
(***************************************************************************)
T_KillReport ==
    /\ Ev("exit") /\ E.why = "kill"
    /\ last[1] = "kill" /\ E.p \in last[2]
    /\ last' = <<"kill", last[2] \ {E.p}>>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, rv, jb>>
    /\ Advance

T_Crash ==
    /\ Ev("crash") /\ Crash(E.p) /\ last' = <<"crash", E.p>> /\ Advance

(***************************************************************************)
(* The foreman.                                                             *)
(***************************************************************************)
T_Ask == Ev("stop_requested") /\ FmAsk /\ Advance
T_KillBegin == Ev("kill_begin") /\ FmKillBegin /\ Advance
T_Kill ==
    /\ Ev("kill") /\ FmKillSend
    /\ last' = <<"kill", {E.targets[i] : i \in 1..Len(E.targets)}>>
    /\ Advance
T_Done == Ev("done") /\ FmDone /\ Advance
T_FmCrash == Ev("fm_crash") /\ FmCrash /\ Advance
T_FmRestart == Ev("fm_restart") /\ FmRestart /\ Advance

(***************************************************************************)
(* The runner and its spool (deploy design, section 5).                     *)
(***************************************************************************)
T_Submit ==
    /\ Ev("submit") /\ E.kind \in RqKinds /\ Submit(E.kind) /\ Advance
T_RunnerTake ==
    /\ Ev("runner_take") /\ E.valid \in BOOLEAN
    /\ RunnerTake(E.valid) /\ Advance
T_RunnerRefuse == Ev("runner_refuse") /\ RunnerRefuse /\ Advance
T_RunnerCheck ==
    /\ Ev("runner_check") /\ E.res \in {"pass", "fail"}
    /\ RunnerCheck(E.res) /\ Advance
T_RunnerFetch == Ev("runner_fetch") /\ RunnerFetch /\ Advance
T_RunnerGate ==
    /\ Ev("runner_gate") /\ E.res \in {"pass", "fail"}
    /\ RunnerGate(E.res) /\ Advance
T_RunnerPublish == Ev("runner_publish") /\ RunnerPublish /\ Advance
T_RunnerMerge == Ev("runner_merge") /\ RunnerMerge /\ Advance
T_RunnerKeepFetch ==
    Ev("runner_keep_fetch") /\ RunnerKeepFetch /\ Advance
T_RunnerKeepRef == Ev("runner_keep_ref") /\ RunnerKeepRef /\ Advance
T_RunnerAnswer ==
    /\ Ev("runner_answer") /\ E.v \in {"granted", "refused"}
    /\ RunnerAnswer /\ last' = <<"runner_answer", E.v>> /\ Advance
T_RunnerCrash == Ev("runner_crash") /\ RunnerCrash /\ Advance
T_RunnerRestart == Ev("runner_restart") /\ RunnerRestart /\ Advance

(***************************************************************************)
(* The callers and the sandbox's answer to a job (lane_containment.tla,     *)
(* "The callers"). The line says which lane the caller passed; the model    *)
(* says the same for the caller (a design trace of a caller that passed     *)
(* the main checkout is rejected here, as the bug's own model is what       *)
(* explains it).                                                            *)
(***************************************************************************)
T_Dispatch ==
    /\ Ev("dispatch") /\ E.caller \in Callers
    /\ E.lane = CallerLane(E.caller)
    /\ Dispatch(E.caller) /\ Advance

T_JobAnswer ==
    /\ Ev("job_answer") /\ E.caller \in Callers
    /\ E.res = JobRes(E.caller)
    /\ JobAnswer(E.caller) /\ Advance

\* An emitter writes one report for every process in a `kill`'s targets: no
\* other event comes while one is still unreported.
NoKillReportPending == last[1] = "kill" => last[2] = {}

TraceNext ==
    \/ T_KillReport
    \/ /\ NoKillReportPending
       /\ \/ T_Launch \/ T_Access("exec") \/ T_Access("read") \/ T_Write
          \/ T_GateSlot \/ T_Guest \/ T_Spawn \/ T_CheckBegin \/ T_CheckResult
          \/ T_Exit \/ T_Crash
          \/ T_Ask \/ T_KillBegin \/ T_Kill \/ T_Done \/ T_FmCrash
          \/ T_FmRestart
          \/ T_Submit \/ T_RunnerTake \/ T_RunnerRefuse \/ T_RunnerCheck
          \/ T_RunnerFetch \/ T_RunnerGate \/ T_RunnerPublish
          \/ T_RunnerMerge \/ T_RunnerKeepFetch \/ T_RunnerKeepRef
          \/ T_RunnerAnswer
          \/ T_RunnerCrash \/ T_RunnerRestart
          \/ T_Dispatch \/ T_JobAnswer
=============================================================================
