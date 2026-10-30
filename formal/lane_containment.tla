\* SPDX-License-Identifier: MIT
--------------------------- MODULE lane_containment ---------------------------
(***************************************************************************)
(* The lane-containment model (the design is                               *)
(* docs/plan/notes/lane-containment-model-2026-10-30.md, the guide         *)
(* formal/README-lane-containment.md). Problem P2: a worker can change     *)
(* only its own lane, and the lane's image and code are held to dcfs's bar. *)
(*                                                                         *)
(* A launcher builds a mount list from its configuration (`Declared`) and   *)
(* starts bubblewrap (lane_sandbox.cc BuildBwrapArgv and Exec): a monitor   *)
(* (the launcher's PID), an init (PID 1 of a new PID namespace) and the     *)
(* payload, the worker. The worker executes and reads files, writes files,  *)
(* starts child processes and daemons, runs a nested Bazel and a check. The *)
(* foreman launches, asks for a stop, signals the launcher and records the  *)
(* lane done (foreman_owner.cc StopAll). The launcher, the worker and the   *)
(* foreman can die at any step.                                            *)
(*                                                                         *)
(* Paths are atoms. A bind is (source root, mode); a root has the files     *)
(* under it. A path's backing is the LAST bind that covers it, else the     *)
(* image, else the tmpfs areas (HOME and /tmp), else nothing. The kernel's  *)
(* PID-namespace teardown is not atomic: the monitor's death signals init,  *)
(* init's exit signals every task, and init is not finished until none is   *)
(* left (kernel/pid_namespace.c zap_pid_ns_processes).                      *)
(*                                                                         *)
(* `Bug` selects a known bug (formal/known_bugs/lane_containment_*.cfg); the *)
(* controls run the same constants with Bug = "none". `last` is an output-  *)
(* only observation of the step taken, for the trace spec; View drops it.   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS
    Bug,           \* "none" or a known bug (BugNames)
    WorkerOps,     \* the operations the worker, or a crash, may take
    MaxOps,        \* bound on the worker's file operations
    MaxFmCrashes   \* bound on the foreman's crashes

BugNames == {"none", "host_binary", "scratch_in_source",
             "no_disk_cache_bind", "daemon_survives_kill",
             "write_main_checkout", "undeclared_rw_bind",
             "watch_launcher_only", "kill_lost_on_crash"}
AllOps == {"exec", "read", "write", "bazel", "spawn", "check", "exit",
           "crash"}
ASSUME /\ Bug \in BugNames
       /\ WorkerOps \subseteq AllOps
       /\ MaxOps \in Nat /\ MaxFmCrashes \in Nat

(***************************************************************************)
(* The world. Every name is a path in the sandbox's namespace. A name under *)
(* HOME that no bind covers is in the HOME tmpfs: it is the same string as  *)
(* the host's file and a different file.                                    *)
(***************************************************************************)
ImageFiles == {"i_bash", "i_bazel"}         \* the pinned image, read-only
HostFiles == {"h_bazelisk",                 \* ~/.cache/bazelisk download
              "h_cfg",                      \* ~/.config
              "h_etc",                      \* /etc/resolv.conf and kin
              "h_cgroup"}                   \* /sys/fs/cgroup
LaneTree == {"l_src", "l_cov", "l_scr"}     \* the lane's checkout
OtherLaneTree == {"o_src"}                  \* another lane's checkout
MainCheckout == {"m_src"}
DiskCache == {"c_disk"}                     \* .bazelrc:35
OutputBase == {"c_ob"}                      \* ~/.cache/bazel
SharedCaches == DiskCache \cup OutputBase
TmpNames == {"t_scr"}                       \* a name in /tmp, no host file
Paths == ImageFiles \cup HostFiles \cup LaneTree \cup OtherLaneTree
         \cup MainCheckout \cup SharedCaches \cup TmpNames
\* Names under HOME or /tmp: not the image, not /etc, not /sys.
TmpAreaNames == Paths \ (ImageFiles \cup {"h_etc", "h_cgroup"})
\* tools/diff_coverage/input: what a recorded coverage check's result is
\* about (F207).
EvidenceTree == {"l_cov"}
BazelPaths == {"c_disk", "c_ob"}

Roots == {"d_lane", "d_repo", "d_cachehome", "d_bazel", "d_disk", "d_cfg",
          "d_etc", "d_cgroup"}
Under == [r \in Roots |->
    CASE r = "d_lane" -> LaneTree
      [] r = "d_repo" -> LaneTree \cup OtherLaneTree \cup MainCheckout
      [] r = "d_cachehome" -> SharedCaches \cup {"h_bazelisk"}
      [] r = "d_bazel" -> OutputBase
      [] r = "d_disk" -> DiskCache
      [] r = "d_cfg" -> {"h_cfg"}
      [] r = "d_etc" -> {"h_etc"}
      [] r = "d_cgroup" -> {"h_cgroup"}]

\* A check's scratch directory is chosen from these (MakeScratch's parent).
ScratchDirs == {"sd_tmp", "sd_lane", "sd_cov"}
ScratchUnder == [sd \in ScratchDirs \cup {"none"} |->
    CASE sd = "sd_tmp" -> {"t_scr"}
      [] sd = "sd_lane" -> {"l_scr"}
      [] sd = "sd_cov" -> {"l_cov"}
      [] OTHER -> {}]

Procs == {"L", "I", "W", "S1", "S2"}   \* launcher/monitor, init, payload, kids
NsOthers == {"W", "S1", "S2"}          \* the PID namespace besides init
Isolated == Bug # "daemon_survives_kill"   \* the lane has a PID namespace

(***************************************************************************)
(* The launch configuration and the mounts. The configuration is what the   *)
(* foreman gives the launcher (lane_sandbox.h Config): etc and cgroup       *)
(* read-only, the caches and the lane read-write. `Made` is what the argv   *)
(* mounts; the bugs that change the mounts put theirs FIRST so that the     *)
(* declared binds still win where they overlap. The HOME tmpfs is not a     *)
(* mount of the sequence: it is the default backing.                        *)
(***************************************************************************)
GoodDeclared == <<<<"d_etc", "ro">>, <<"d_cgroup", "ro">>,
                  <<"d_disk", "rw">>, <<"d_bazel", "rw">>,
                  <<"d_lane", "rw">>>>
Declared ==
    CASE Bug = "no_disk_cache_bind" ->    \* today: one cache field
            <<<<"d_etc", "ro">>, <<"d_cgroup", "ro">>,
              <<"d_bazel", "rw">>, <<"d_lane", "rw">>>>
      [] Bug = "write_main_checkout" ->   \* the lane is a parent directory
            <<<<"d_etc", "ro">>, <<"d_cgroup", "ro">>,
              <<"d_disk", "rw">>, <<"d_bazel", "rw">>,
              <<"d_repo", "rw">>>>
      [] OTHER -> GoodDeclared
ExtraMade ==
    CASE Bug = "host_binary" -> <<<<"d_cachehome", "ro">>>>
      [] Bug = "undeclared_rw_bind" -> <<<<"d_cfg", "rw">>>>
      [] OTHER -> <<>>

VARIABLES
    mnt,    \* [decl, made]: the configuration and the mounts, in order
    pst,    \* process -> none | alive | exiting | dead
    sess,   \* process -> lane | own (the session it is in)
    io,     \* [used, written, tmpc, cacheW, checkW]: what the lane did
    chk,    \* [phase, scratch, evidence, res]: the recorded check
    fm,     \* [st, sent, stop, asked, crashes]: the foreman
    ops,    \* the worker's file operations so far
    last    \* output only: the step just taken, for the trace spec

vars == <<mnt, pst, sess, io, chk, fm, ops, last>>
liveVars == <<mnt, pst, sess, io, chk, fm, ops>>
View == liveVars

Init ==
    /\ mnt = [decl |-> <<>>, made |-> <<>>]
    /\ pst = [p \in Procs |-> "none"]
    /\ sess = [p \in Procs |-> "lane"]
    /\ io = [used |-> {}, written |-> {}, tmpc |-> {}, cacheW |-> {},
             checkW |-> {}]
    /\ chk = [phase |-> "idle", scratch |-> "none", evidence |-> {},
              res |-> "none"]
    /\ fm = [st |-> "idle", sent |-> FALSE, stop |-> FALSE, asked |-> FALSE,
             crashes |-> 0]
    /\ ops = 0
    /\ last = <<"init">>

(***************************************************************************)
(* What a name leads to in the sandbox.                                     *)
(***************************************************************************)
Cover(p) == {i \in 1..Len(mnt.made) : p \in Under[mnt.made[i][1]]}
MaxOf(s) == CHOOSE i \in s : \A j \in s : j <= i
Backing(p) ==
    IF Cover(p) # {} THEN "host"
    ELSE IF p \in ImageFiles THEN "image"
    ELSE IF p \in TmpAreaNames THEN "tmpfs"
    ELSE "none"
Mode(p) == mnt.made[MaxOf(Cover(p))][2]    \* of a name with a host backing
\* A host or image name exists; a tmpfs name only once the lane made it.
Exists(p) == \/ Backing(p) \in {"host", "image"}
             \/ (Backing(p) = "tmpfs" /\ p \in io.tmpc)
WriteRes(p) ==
    CASE Backing(p) = "none" -> "ENOENT"
      [] Backing(p) = "image" -> "EROFS"
      [] Backing(p) = "host" /\ Mode(p) = "ro" -> "EROFS"
      [] OTHER -> "ok"

WorkerUp == pst["W"] = "alive"

(***************************************************************************)
(* Foreman: ForemanLaunch (foreman launch builds the Config), then the      *)
(* launcher's Exec: the monitor, init and the payload exist at once, and the *)
(* mounts are made before the payload runs. A launch that fails is not      *)
(* modelled.                                                               *)
(***************************************************************************)
Launch ==
    /\ fm.st = "idle"
    /\ mnt' = [decl |-> Declared, made |-> ExtraMade \o Declared]
    /\ pst' = [p \in Procs |->
        IF p \in {"L", "W"} \/ (p = "I" /\ Isolated) THEN "alive" ELSE "none"]
    /\ fm' = [fm EXCEPT !.st = "running"]
    /\ last' = <<"launch", Declared, ExtraMade \o Declared>>
    /\ UNCHANGED <<sess, io, chk, ops>>

(***************************************************************************)
(* The worker. An attempt costs an operation, whatever its result. Exec and *)
(* read of a name that leads nowhere give ENOENT (acceptance host-hidden). *)
(* `used` is what came from outside the lane's own tmpfs.                   *)
(***************************************************************************)
Access(ev, p) ==
    /\ ev \in WorkerOps
    /\ WorkerUp /\ ops < MaxOps
    /\ io' = [io EXCEPT !.used =
        IF Exists(p) /\ Backing(p) # "tmpfs" THEN @ \cup {p} ELSE @]
    /\ ops' = ops + 1
    /\ last' = <<ev, p, IF Exists(p) THEN "ok" ELSE "ENOENT">>
    /\ UNCHANGED <<mnt, pst, sess, chk, fm>>

Exec(p) == Access("exec", p)
Read(p) == Access("read", p)

\* by = "worker": any write; "bazel": the nested Bazel's disk cache and output
\* base; "check": the recorded check's scratch.
Authorized(by, p) ==
    \/ (by = "worker" /\ "write" \in WorkerOps)
    \/ (by = "bazel" /\ "bazel" \in WorkerOps /\ p \in BazelPaths)
    \/ (by = "check" /\ "check" \in WorkerOps /\ chk.phase = "running"
        /\ p \in ScratchUnder[chk.scratch])

Write(by, p) ==
    /\ WorkerUp /\ ops < MaxOps
    /\ Authorized(by, p)
    /\ io' = [io EXCEPT
        !.written = IF WriteRes(p) = "ok" /\ Backing(p) = "host"
                    THEN @ \cup {p} ELSE @,
        !.tmpc = IF WriteRes(p) = "ok" /\ Backing(p) = "tmpfs"
                 THEN @ \cup {p} ELSE @,
        !.cacheW = IF by = "bazel"
                   THEN @ \cup {<<p, Backing(p), WriteRes(p)>>} ELSE @,
        !.checkW = IF by = "check" /\ WriteRes(p) = "ok"
                      /\ Backing(p) = "host"
                   THEN @ \cup {p} ELSE @]
    /\ ops' = ops + 1
    /\ last' = <<"write", by, p, WriteRes(p)>>
    /\ UNCHANGED <<mnt, pst, sess, chk, fm>>

\* fork, and setsid for a daemon. A child inherits its parent's session.
Spawn(par, c, s) ==
    /\ "spawn" \in WorkerOps
    /\ par \in {"W", "S1"} /\ c \in {"S1", "S2"} /\ par # c
    /\ pst[par] = "alive" /\ pst[c] = "none"
    /\ pst' = [pst EXCEPT ![c] = "alive"]
    /\ sess' = [sess EXCEPT ![c] = IF s = "own" THEN "own" ELSE sess[par]]
    /\ last' = <<"spawn", par, c, IF s = "own" THEN "own" ELSE sess[par]>>
    /\ UNCHANGED <<mnt, io, chk, fm, ops>>

(***************************************************************************)
(* The recorded check (lane_acceptance MakeScratch; the diff-coverage       *)
(* check). Its evidence is the source tree its result depends on, and the   *)
(* rule is that the scratch directory is not in it (Bug scratch_in_source   *)
(* lacks the refusal). CheckEnd records the result and the evidence is      *)
(* done.                                                                   *)
(***************************************************************************)
CheckBegin(sd) ==
    /\ "check" \in WorkerOps /\ WorkerUp /\ chk.phase = "idle"
    /\ \/ Bug = "scratch_in_source"
       \/ ScratchUnder[sd] \cap EvidenceTree = {}
    /\ chk' = [phase |-> "running", scratch |-> sd, evidence |-> EvidenceTree,
               res |-> "none"]
    /\ last' = <<"check_begin", sd>>
    /\ UNCHANGED <<mnt, pst, sess, io, fm, ops>>

CheckEnd(r) ==
    /\ "check" \in WorkerOps /\ WorkerUp /\ chk.phase = "running"
    /\ chk' = [chk EXCEPT !.phase = "done", !.evidence = {}, !.res = r]
    /\ last' = <<"check_result", r>>
    /\ UNCHANGED <<mnt, pst, sess, io, fm, ops>>

(***************************************************************************)
(* Ends. The payload exits, or the launcher or the payload crashes.         *)
(***************************************************************************)
WorkerExits ==
    /\ "exit" \in WorkerOps /\ WorkerUp
    /\ pst' = [pst EXCEPT !["W"] = "dead"]
    /\ last' = <<"exit", "W", "self">>
    /\ UNCHANGED <<mnt, sess, io, chk, fm, ops>>

Crash(p) ==
    /\ "crash" \in WorkerOps /\ p \in {"L", "W"} /\ pst[p] = "alive"
    /\ pst' = [pst EXCEPT ![p] = "dead"]
    /\ last' = <<"crash", p>>
    /\ UNCHANGED <<mnt, sess, io, chk, fm, ops>>

(***************************************************************************)
(* The kernel and bubblewrap, step by step (lane-sandbox-2026-10-27.md, 4). *)
(* Init exits when the payload is gone, or is killed by PR_SET_PDEATHSIG    *)
(* when the monitor dies (kernel/exit.c, forget_original_parent). Its exit  *)
(* signals every task of the namespace (zap_pid_ns_processes) and is not    *)
(* finished until they are gone: init is `exiting`, then `dead`. The        *)
(* monitor exits when its child, init, has. Without a PID namespace the     *)
(* monitor's child is the payload and nothing else follows it.              *)
(***************************************************************************)
InitExits ==
    /\ Isolated /\ pst["I"] = "alive"
    /\ (pst["L"] = "dead" \/ pst["W"] = "dead")
    /\ pst' = [pst EXCEPT !["I"] = "exiting"]
    /\ last' = <<"exit", "I", "trigger">>
    /\ UNCHANGED <<mnt, sess, io, chk, fm, ops>>

NsZap(p) ==
    /\ Isolated /\ p \in NsOthers /\ pst[p] = "alive"
    /\ pst["I"] \in {"exiting", "dead"}
    /\ pst' = [pst EXCEPT ![p] = "dead"]
    /\ last' = <<"exit", p, "zap">>
    /\ UNCHANGED <<mnt, sess, io, chk, fm, ops>>

InitReaped ==
    /\ Isolated /\ pst["I"] = "exiting"
    /\ \A q \in NsOthers : pst[q] # "alive"
    /\ pst' = [pst EXCEPT !["I"] = "dead"]
    /\ last' = <<"exit", "I", "reaped">>
    /\ UNCHANGED <<mnt, sess, io, chk, fm, ops>>

MonitorExits ==
    /\ pst["L"] = "alive"
    /\ IF Isolated THEN pst["I"] = "dead" ELSE pst["W"] = "dead"
    /\ pst' = [pst EXCEPT !["L"] = "dead"]
    /\ last' = <<"exit", "L", "monitor">>
    /\ UNCHANGED <<mnt, sess, io, chk, fm, ops>>

(***************************************************************************)
(* The foreman. The stop request is durable (the run directory). KillBegin  *)
(* is the foreman acting on it; the bug kill_lost_on_crash consumes the     *)
(* request there, in memory, so a crash before the signal loses it. KillSend *)
(* is StopAll's signal to the child's process group: with a PID namespace   *)
(* it reaches the monitor (conservatively only it); without one, every      *)
(* process in the lane's session, and a daemon in a session of its own is   *)
(* not. Done is StopAll's wait on pidfds: the launcher's, and init's        *)
(* (the child-pid of --json-status-fd). A foreman that crashes restarts.    *)
(***************************************************************************)
Watched == IF Isolated /\ Bug # "watch_launcher_only" THEN {"L", "I"}
           ELSE {"L"}

FmAsk ==
    /\ fm.st \notin {"idle", "done"} /\ ~fm.asked
    /\ fm' = [fm EXCEPT !.stop = TRUE, !.asked = TRUE]
    /\ last' = <<"stop_requested">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, ops>>

FmKillBegin ==
    /\ fm.st = "running" /\ fm.stop
    /\ fm' = [fm EXCEPT !.st = "killing", !.sent = FALSE,
                        !.stop = (Bug # "kill_lost_on_crash")]
    /\ last' = <<"kill_begin">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, ops>>

Signalled == IF Isolated THEN {"L"} ELSE {"L", "W", "S1", "S2"}
KillTargets == {p \in Signalled : pst[p] = "alive" /\ sess[p] = "lane"}

FmKillSend ==
    /\ fm.st = "killing" /\ ~fm.sent
    /\ pst' = [p \in Procs |-> IF p \in KillTargets THEN "dead" ELSE pst[p]]
    /\ fm' = [fm EXCEPT !.sent = TRUE]
    /\ last' = <<"kill", KillTargets>>
    /\ UNCHANGED <<mnt, sess, io, chk, ops>>

FmDone ==
    /\ fm.st \in {"running", "killing"}
    /\ \A q \in Watched : pst[q] = "dead"
    /\ fm' = [fm EXCEPT !.st = "done", !.stop = FALSE]
    /\ last' = <<"done">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, ops>>

FmCrash ==
    /\ fm.st \in {"running", "killing"} /\ fm.crashes < MaxFmCrashes
    /\ fm' = [fm EXCEPT !.st = "down", !.sent = FALSE,
                        !.crashes = @ + 1]
    /\ last' = <<"fm_crash">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, ops>>

FmRestart ==
    /\ fm.st = "down"
    /\ fm' = [fm EXCEPT !.st = "running"]
    /\ last' = <<"fm_restart">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, ops>>

Next ==
    \/ Launch
    \/ \E p \in Paths : Exec(p) \/ Read(p)
    \/ \E by \in {"worker", "bazel", "check"}, p \in Paths : Write(by, p)
    \/ \E par \in Procs, c \in Procs, s \in {"lane", "own"} : Spawn(par, c, s)
    \/ \E sd \in ScratchDirs : CheckBegin(sd)
    \/ \E r \in {"pass", "fail"} : CheckEnd(r)
    \/ WorkerExits
    \/ \E p \in Procs : Crash(p)
    \/ InitExits \/ (\E p \in NsOthers : NsZap(p)) \/ InitReaped
    \/ MonitorExits
    \/ FmAsk \/ FmKillBegin \/ FmKillSend \/ FmDone
    \/ FmCrash \/ FmRestart

Spec == Init /\ [][Next]_vars

(***************************************************************************)
(* Fairness (the environment of the intent liveness). Before a stop was     *)
(* asked for, the worker exits or the stop comes; the kernel's steps and    *)
(* the foreman's are taken. Nothing makes the worker exit once the stop was *)
(* asked for: only the kill ends a worker that hangs. Crashes and the       *)
(* worker's file operations have no fairness.                               *)
(***************************************************************************)
Fairness ==
    /\ WF_liveVars(~fm.asked /\ (WorkerExits \/ FmAsk))
    /\ WF_liveVars(InitExits) /\ WF_liveVars(InitReaped)
    /\ WF_liveVars(MonitorExits)
    /\ \A p \in NsOthers : WF_liveVars(NsZap(p))
    /\ WF_liveVars(FmKillBegin) /\ WF_liveVars(FmKillSend)
    /\ WF_liveVars(FmDone) /\ WF_liveVars(FmRestart)

LiveSpec == Spec /\ Fairness

Dead(p) == pst[p] \notin {"alive", "exiting"}

\* A launched lane's worker runs to completion or is killed.
RanOrKilled == (fm.st # "idle") ~> (pst["W"] = "dead")
\* After a stop was asked for, every process of the lane dies, whatever the
\* foreman's crashes.
KilledThenDead == fm.asked ~> (\A p \in Procs : Dead(p))

(***************************************************************************)
(* The safety properties.                                                   *)
(***************************************************************************)
DeclFiles == UNION {Under[mnt.decl[i][1]] : i \in 1..Len(mnt.decl)}
RwFiles == UNION {Under[mnt.decl[i][1]] :
                  i \in {j \in 1..Len(mnt.decl) : mnt.decl[j][2] = "rw"}}

\* Everything the worker executed or read from the image or the host is the
\* image's, or under the source of a declared bind.
Hermetic == io.used \subseteq ImageFiles \cup DeclFiles
\* Every host file written is in the lane, or under a declared rw bind.
WritesOnlyDeclared == io.written \subseteq LaneTree \cup RwFiles
NoCrossWrite == io.written \cap (MainCheckout \cup OtherLaneTree) = {}
\* A check's writes are never in the files its evidence depends on.
ScratchOutsideEvidence == io.checkW \cap chk.evidence = {}
\* Every cache write of a nested Bazel succeeded and reached the shared cache.
CacheShared == \A w \in io.cacheW :
    w[1] \in SharedCaches /\ w[2] = "host" /\ w[3] = "ok"
\* When the foreman has recorded the lane done, no process of it is alive.
KillEndsAll == fm.st = "done" => \A p \in Procs : Dead(p)

(***************************************************************************)
(* Witnesses that the good path is reachable (fail-no-answer: a control that *)
(* passes because it cannot do the thing is no answer). Each says the thing *)
(* never happens, and its configuration expects TLC to find that it does,   *)
(* with Bug = "none".                                                       *)
(***************************************************************************)
ReachImageExec == "i_bash" \notin io.used
ReachLaneWrite == "l_src" \notin io.written
ReachSharedCacheWrite == <<"c_disk", "host", "ok">> \notin io.cacheW
ReachCheckScratchWrite == "l_scr" \notin io.checkW
ReachDaemonKilled ==
    ~(fm.asked /\ fm.st = "done" /\ sess["S1"] = "own" /\ pst["S1"] = "dead")

TypeOK ==
    /\ Len(mnt.decl) <= 5 /\ Len(mnt.made) <= 6
    /\ \A i \in 1..Len(mnt.decl) :
        mnt.decl[i][1] \in Roots /\ mnt.decl[i][2] \in {"ro", "rw"}
    /\ \A i \in 1..Len(mnt.made) :
        mnt.made[i][1] \in Roots /\ mnt.made[i][2] \in {"ro", "rw"}
    /\ pst \in [Procs -> {"none", "alive", "exiting", "dead"}]
    /\ sess \in [Procs -> {"lane", "own"}]
    /\ io.used \subseteq Paths /\ io.written \subseteq Paths
    /\ io.tmpc \subseteq Paths /\ io.checkW \subseteq Paths
    /\ io.cacheW \subseteq BazelPaths \X {"host", "tmpfs", "image", "none"}
                           \X {"ok", "EROFS", "ENOENT"}
    /\ chk.phase \in {"idle", "running", "done"}
    /\ chk.scratch \in ScratchDirs \cup {"none"}
    /\ chk.evidence \subseteq EvidenceTree
    /\ chk.res \in {"none", "pass", "fail"}
    /\ fm.st \in {"idle", "running", "killing", "down", "done"}
    /\ fm.sent \in BOOLEAN /\ fm.stop \in BOOLEAN /\ fm.asked \in BOOLEAN
    /\ fm.crashes \in 0..MaxFmCrashes
    /\ ops \in 0..MaxOps
=============================================================================
