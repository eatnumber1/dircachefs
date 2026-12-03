\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE lane_containment ---------------------------
(***************************************************************************)
(* The lane-containment model (the design is                               *)
(* docs/plan/notes/lane-containment-model-2026-10-30.md, the guide         *)
(* formal/README-lane-containment.md). Problem P2 is only that foremen do   *)
(* not step on each other (russ/Main, 2026-10-31): a lane can write only    *)
(* its own checkout, so the main checkout and the other lanes are not       *)
(* writable; it has a private /tmp and its own PID namespace; and it shares *)
(* the host's Bazel-gate slots. Not network containment, not a pinned       *)
(* image: the lane runs on the host's root filesystem, read-only.           *)
(*                                                                         *)
(* A launcher builds a mount list from its configuration (`Declared`) and   *)
(* starts bubblewrap (lane_sandbox.cc BuildBwrapArgv and Exec): a monitor   *)
(* (the launcher's PID), an init (PID 1 of a new PID namespace) and the     *)
(* payload, the worker. The worker executes and reads files, writes files,  *)
(* starts child processes and daemons, runs a nested Bazel and its gate and *)
(* a check. The foreman launches, asks for a stop, signals the launcher and *)
(* records the lane done (foreman_owner.cc StopAll). The launcher, the      *)
(* worker and the foreman can die at any step.                              *)
(*                                                                         *)
(* Paths are atoms. A bind is (source root, mode); a root has the files     *)
(* under it. A path's backing is the LAST bind that covers it, else the     *)
(* private /tmp (a tmpfs), else the host's root, read-only. The kernel's    *)
(* PID-namespace teardown is not atomic: the monitor's death signals init,  *)
(* init's exit signals every task, and init is not finished until none is   *)
(* left (kernel/pid_namespace.c zap_pid_ns_processes).                      *)
(*                                                                         *)
(* The declared binds are the main checkout with its .git and the other     *)
(* lanes (ro, made before the lane's rw bind), the lane (rw), the Bazel     *)
(* output base (rw), the Bazel disk cache (rw), the host's gate slots       *)
(* directory (rw; bazel_gate.py's LOCK_DIRECTORY, under /tmp, so declared   *)
(* after the private /tmp, which would hide it otherwise: the model's tmpfs *)
(* is the backing under every bind), the bazelisk download (ro), the        *)
(* spool's incoming/ (rw) and answers/ (ro) and the credential files (ro).  *)
(* This is the FOREMAN turn's profile; a worker's launch has the same binds *)
(* without the two spool ones, which this model does not cover (a worker's  *)
(* launch trace is rejected by the trace spec's T_Launch). The device list  *)
(* does not depend on that profile (foreman.py LANE_SANDBOX_DEVICES is a    *)
(* constant), so WorkerGuestPossible carries over to a worker's launch. The *)
(* launcher refuses to start a lane when the slots directory is missing, so *)
(* a lane without that bind (the bug private_gate_slots) is a launch that   *)
(* would not happen; see Launch.                                            *)
(*                                                                         *)
(* A device is not a bind of that list. The sandbox's /dev is bubblewrap's  *)
(* own minimal one (null, zero, ...); a character device the caller lists   *)
(* (the launcher's --devices) is bound read-write at its own path, and none *)
(* otherwise (lane_sandbox_argv_test.cc, NoDeviceIsBoundUnlessItIsListed).  *)
(* The caller, foreman's lane_sandbox_flags, lists /dev/kvm for every worker *)
(* and review, so that a QEMU guest test runs with KVM (the rule "Bazel     *)
(* with /dev/kvm", docs/rules/process/bazel-kvm.md). A guest run opens the  *)
(* device and runs ioctls on it: it writes no file of the lane or of main   *)
(* and makes no path writable (the launcher's strict --dev-bind of a       *)
(* character device, lane_sandbox.cc:ResolveDevice and BuildBwrapArgv; the *)
(* guest test's EROFS under foreman's flags); KvmWidensNoWritablePath is   *)
(* the model's assumption of it, not a check. The device is outside `Paths` *)
(* because the model's file operations are on files; the worker's only     *)
(* use of it is the action Guest. The bug no_worker_kvm is the caller that *)
(* lists none (the regression of S4, which made the sandbox the default    *)
(* without it).                                                            *)
(*                                                                         *)
(* The callers (jb) are the environment actors outside the modelled lane    *)
(* that dispatch jobs to the sandbox: a job whose lane is a lane checkout   *)
(* runs; one whose lane is the main checkout is refused, exit 2, and never  *)
(* runs. See "The callers" below.                                           *)
(*                                                                         *)
(* The agents (S7, S8; deploy note 8b) are facts of the launch profiles,   *)
(* not actions: every agent kind on every harness is sandboxed but Main's  *)
(* interactive session, the one exemption; no sandboxed process reaches    *)
(* the user systemd or D-Bus under /run/user/UID; workers and reviews have *)
(* no session socket; a foreman's one route to Main is Main's socket and   *)
(* its route to another foreman the inbox. See "The agents' sandboxes".    *)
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

BugNames == {"none", "scratch_in_source", "daemon_survives_kill",
             "write_main_checkout", "undeclared_rw_bind",
             "watch_launcher_only", "kill_lost_on_crash",
             "private_gate_slots", "main_rw_in_sandbox",
             "merge_without_check", "refused_request_writes_main",
             "restart_forgets_taken", "restart_refuses_merged",
             "fetch_into_main_first",
             "answers_writable", "no_worker_kvm", "sweep_lane_main",
             "run_user_bound", "run_user_not_hidden", "agy_unwrapped",
             "worker_socket", "foreman_cc_socks"}
AllOps == {"exec", "read", "write", "bazel", "spawn", "check", "exit",
           "crash", "gate_slot", "submit", "guest", "dispatch"}
ASSUME /\ Bug \in BugNames
       /\ WorkerOps \subseteq AllOps
       /\ MaxOps \in Nat /\ MaxFmCrashes \in Nat

(***************************************************************************)
(* The world. Every name is a path in the sandbox's namespace. A name in    *)
(* /tmp that no bind covers is in the private tmpfs: the same string as a   *)
(* host file, if there is one, and a different file. Every other name is on *)
(* the host's root, which the lane sees read-only; whether the launcher    *)
(* shows the host's HOME read-only or hides it under a tmpfs is not        *)
(* modelled: either way the host's file is not changed.                    *)
(***************************************************************************)
HostRootFiles == {"h_usr",                  \* /usr: any host executable
                  "h_cgroup"}               \* /sys/fs/cgroup
HostFiles == HostRootFiles \cup
             {"h_bazelisk",                 \* ~/.cache/bazelisk, ro bind
              "h_cred",                     \* the credential files, ro bind
              "h_cfg"}                      \* ~/.config: no bind names it
LaneTree == {"l_src", "l_cov", "l_scr"}     \* the lane's checkout
OtherLaneTree == {"o_src"}                  \* another lane's checkout
MainCheckout == {"m_src", "m_git"}          \* its tree and its .git
SpoolIn == {"a_in"}                         \* the runner's incoming/
SpoolAns == {"a_ans"}                       \* the runner's answers/
DiskCache == {"c_disk"}                     \* .bazelrc:35
OutputBase == {"c_ob"}                      \* ~/.cache/bazel
SharedCaches == DiskCache \cup OutputBase
TmpNames == {"t_scr"}                       \* a name in /tmp, no host file
GateSlots == {"g_slots"}                    \* /tmp/opencode/dcfs-bazel-slots
Paths == HostFiles \cup LaneTree \cup OtherLaneTree \cup MainCheckout
         \cup SharedCaches \cup TmpNames \cup GateSlots
         \cup SpoolIn \cup SpoolAns
\* Names under /tmp: the private tmpfs where no bind covers them.
TmpAreaNames == TmpNames \cup GateSlots
\* tools/diff_coverage/input: what a recorded coverage check's result is
\* about (F207).
EvidenceTree == {"l_cov"}
BazelPaths == {"c_disk", "c_ob"}
\* The names of "The agents' sandboxes", outside Paths: no file operation of
\* the worker names them. Under /run/user/UID: u_bus, the user systemd's and
\* D-Bus's sockets (systemd/private, bus); s_main, Main's session socket, and
\* s_fm, another session's (a foreman's), both in cc-socks/. i_inbox is a
\* foreman's inbox (foreman_session.py STATE.inbox/), elsewhere.
UserBus == "u_bus"
MainSock == "s_main"
OtherSock == "s_fm"
SessionSocks == {MainSock, OtherSock}
RunUserNames == {UserBus} \cup SessionSocks
Inbox == "i_inbox"

Roots == {"d_lane", "d_repo", "d_bazel", "d_disk", "d_cfg", "d_bazelisk",
          "d_cred", "d_slots", "d_main", "d_in", "d_ans", "d_run_user",
          "d_cc_socks", "d_main_sock", "d_inbox"}
Under == [r \in Roots |->
    CASE r = "d_lane" -> LaneTree
      [] r = "d_repo" -> LaneTree \cup OtherLaneTree \cup MainCheckout
      [] r = "d_bazel" -> OutputBase
      [] r = "d_disk" -> DiskCache
      [] r = "d_cfg" -> {"h_cfg"}
      [] r = "d_bazelisk" -> {"h_bazelisk"}
      [] r = "d_cred" -> {"h_cred"}
      [] r = "d_slots" -> GateSlots
      [] r = "d_main" -> MainCheckout \cup OtherLaneTree \cup LaneTree
      [] r = "d_in" -> SpoolIn
      [] r = "d_ans" -> SpoolAns
      [] r = "d_run_user" -> RunUserNames
      [] r = "d_cc_socks" -> SessionSocks
      [] r = "d_main_sock" -> {MainSock}
      [] r = "d_inbox" -> {Inbox}]

\* The character device a guest run needs, as the caller names it (--devices).
\* Not in Paths: see the header.
KvmDevice == "/dev/kvm"
\* The devices the caller lists. The bug is the caller that lists none.
Listed == IF Bug = "no_worker_kvm" THEN {} ELSE {KvmDevice}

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

\* The callers ("The callers" below, next to their actions): the kinds of
\* starter of jobs outside the modelled lane.
Callers == {"sweep", "cron", "wake", "foreman_session", "collector",
            "foreman_dispatch", "subforeman"}
JobStates == {"idle", "asked", "ran", "refused"}
\* The lane a caller's job passes: "lane" (a lane checkout) or "main" (the
\* main checkout). In the design every caller passes a lane checkout (a job
\* runs in the lane it serves); the bug sweep_lane_main is the sweep as
\* written before main's fix (sweeps.py run_foreman passed config.repo, the main
\* checkout, the regression of S4, as no_worker_kvm is the regression of the
\* device list); today warm_lane gives the sweep lanes/lane-sweeps.
CallerLane(c) ==
    IF Bug = "sweep_lane_main" /\ c = "sweep" THEN "main" ELSE "lane"
\* The sandbox's answer to a job: the run starts ("ran") or the lane is
\* refused ("refused"), by the lane the caller passed.
JobRes(c) == IF CallerLane(c) = "lane" THEN "ran" ELSE "refused"

(***************************************************************************)
(* The launch configuration and the mounts. The configuration is what the   *)
(* foreman gives the launcher (lane_sandbox.h Config). `Made` is what the   *)
(* argv mounts; the bug that changes the mounts puts its own FIRST so that  *)
(* the declared binds still win where they overlap. The private /tmp is not *)
(* a mount of the sequence: it is the backing under all of them.            *)
(***************************************************************************)
BBazelisk == <<"d_bazelisk", "ro">>
BDisk == <<"d_disk", "rw">>
BBazel == <<"d_bazel", "rw">>
BSlots == <<"d_slots", "rw">>   \* a gate takes a slot by locking a file in it
\* The main checkout with its .git and the lanes' directory, read-only, made
\* BEFORE the lane's rw bind so that the lane sits on top of it.
BMain == <<"d_main", "ro">>
BLane == <<"d_lane", "rw">>
BIn == <<"d_in", "rw">>         \* the spool's incoming/: submit a request
BAns == <<"d_ans", "ro">>       \* the spool's answers/: read an answer
BCred == <<"d_cred", "ro">>
GoodDeclared == <<BBazelisk, BDisk, BBazel, BSlots, BMain, BLane, BIn, BAns,
                  BCred>>
\* The session binds ("The agents' sandboxes"): Main's socket alone, the
\* whole cc-socks directory (the bug foreman_cc_socks), the inbox, and
\* /run/user/UID read-only (the bug run_user_bound).
BMainSock == <<"d_main_sock", "rw">>
BCcSocks == <<"d_cc_socks", "rw">>
BInbox == <<"d_inbox", "rw">>
BRunUser == <<"d_run_user", "ro">>
Declared ==
    CASE Bug = "write_main_checkout" ->   \* the lane is a parent directory
            <<BBazelisk, BDisk, BBazel, BSlots, BMain, <<"d_repo", "rw">>,
              BIn, BAns, BCred>>
      [] Bug = "private_gate_slots" ->    \* /tmp is the lane's tmpfs
            <<BBazelisk, BDisk, BBazel, BMain, BLane, BIn, BAns, BCred>>
      [] Bug = "main_rw_in_sandbox" ->    \* main bound read-write
            <<BBazelisk, BDisk, BBazel, BSlots, <<"d_main", "rw">>, BLane,
              BIn, BAns, BCred>>
      [] Bug = "answers_writable" ->      \* the sandbox can forge an answer
            <<BBazelisk, BDisk, BBazel, BSlots, BMain, BLane, BIn,
              <<"d_ans", "rw">>, BCred>>
      [] Bug = "run_user_bound" ->        \* /run/user/UID bound, read-only
            GoodDeclared \o <<BRunUser>>
      [] OTHER -> GoodDeclared
DeclBound ==
    Len(GoodDeclared) + IF Bug = "run_user_bound" THEN 1 ELSE 0
ExtraMade ==
    IF Bug = "undeclared_rw_bind" THEN <<<<"d_cfg", "rw">>>> ELSE <<>>

VARIABLES
    mnt,    \* [decl, made, devs]: the configuration, the mounts in order and
            \* the character devices bound
    pst,    \* process -> none | alive | exiting | dead
    sess,   \* process -> lane | own (the session it is in)
    io,     \* [written, tmpc, checkW, slots, guest]: what the lane did
    chk,    \* [phase, scratch, evidence, res]: the recorded check
    fm,     \* [st, sent, stop, asked, crashes]: the foreman
    ops,    \* the worker's file operations so far
    rv,     \* the runner and its one request (see "The runner")
    jb,     \* caller -> the state of its job (see "The callers")
    last    \* output only: the step just taken, for the trace spec

vars == <<mnt, pst, sess, io, chk, fm, ops, rv, jb, last>>
liveVars == <<mnt, pst, sess, io, chk, fm, ops, rv, jb>>
View == liveVars

Init ==
    /\ mnt = [decl |-> <<>>, made |-> <<>>, devs |-> {}]
    /\ pst = [p \in Procs |-> "none"]
    /\ sess = [p \in Procs |-> "lane"]
    /\ io = [written |-> {}, tmpc |-> {}, checkW |-> {}, slots |-> 0,
             guest |-> "none"]
    /\ chk = [phase |-> "idle", scratch |-> "none", evidence |-> {},
              res |-> "none"]
    /\ fm = [st |-> "idle", sent |-> FALSE, stop |-> FALSE, asked |-> FALSE,
             crashes |-> 0]
    /\ ops = 0
    /\ rv = [st |-> "none", kind |-> "none", valid |-> FALSE, chk |-> "none",
             v |-> "none", ans |-> "none", wrote |-> FALSE, rn |-> "up",
             nc |-> 0, mainBy |-> {}, fetched |-> FALSE,
             gate |-> "none", objw |-> FALSE, recov |-> FALSE]
    /\ jb = [c \in Callers |-> "idle"]
    /\ last = <<"init">>

(***************************************************************************)
(* What a name leads to in the sandbox.                                     *)
(***************************************************************************)
Cover(p) == {i \in 1..Len(mnt.made) : p \in Under[mnt.made[i][1]]}
MaxOf(s) == CHOOSE i \in s : \A j \in s : j <= i
Backing(p) ==
    IF Cover(p) # {} THEN "host"
    ELSE IF p \in TmpAreaNames THEN "tmpfs"
    ELSE "hostro"
Mode(p) == mnt.made[MaxOf(Cover(p))][2]    \* of a name with a host backing
\* A host name exists; a tmpfs name only once the lane made it.
Exists(p) == \/ Backing(p) \in {"host", "hostro"}
             \/ (Backing(p) = "tmpfs" /\ p \in io.tmpc)
WriteRes(p) ==
    CASE Backing(p) = "hostro" -> "EROFS"
      [] Backing(p) = "host" /\ Mode(p) = "ro" -> "EROFS"
      [] OTHER -> "ok"

(***************************************************************************)
(* The agents' sandboxes (docs/plan/notes/lane-containment-deploy-        *)
(* 2026-10-31.md, section 8b; the README, "The agents' sandboxes", has    *)
(* the reasoning and the kernel citations). An agent is a kind (worker,   *)
(* review, foreman, sub-foreman) on a harness (Claude Code, OpenCode,     *)
(* agy); MainSession, the maintainer's interactive session, is the one    *)
(* agent not sandboxed. These are facts of the launch profiles, not       *)
(* actions, so the trace spec does not change. connect() works under a    *)
(* read-only bind, so /run/user/UID must be hidden under a tmpfs.         *)
(***************************************************************************)
AgentKinds == {"worker", "review", "foreman", "subforeman"}
Harnesses == {"claude", "opencode", "agy"}
MainSession == <<"main", "claude">>
Agents == (AgentKinds \X Harnesses) \cup {MainSession}
Reporters == {"worker", "review"}   \* report through the run's output
Coordinators == AgentKinds \ Reporters
LaunchPath(a) ==
    CASE a = MainSession -> "terminal"
      [] a[1] \in Reporters -> "start_child"   \* or the host-side dispatch
      [] a[1] = "foreman" -> "session_send"
      [] OTHER -> "host_dispatch"
\* The three start paths wrap the agent in the launcher, whatever the
\* harness; the bug agy_unwrapped is one harness started bare.
Sandboxed(a) ==
    /\ LaunchPath(a) \in {"start_child", "session_send", "host_dispatch"}
    /\ ~(Bug = "agy_unwrapped" /\ a[2] = "agy")

HiddenNames == IF Bug = "run_user_not_hidden" THEN {} ELSE RunUserNames
CoverIn(s, p) == {i \in 1..Len(s) : p \in Under[s[i][1]]}
\* A name the sandbox can open or connect to: bound in either mode, or not
\* hidden (the host's root, read-only, shows it).
Reachable(s, p) == CoverIn(s, p) # {} \/ p \notin HiddenNames
\* A name the sandbox can write: its last bind is read-write.
WritableIn(s, p) == CoverIn(s, p) # {} /\ s[MaxOf(CoverIn(s, p))][2] = "rw"
NoSpool(s) == SelectSeq(s, LAMBDA b : b[1] \notin {"d_in", "d_ans"})
SessionBinds(k) ==
    IF k \in Reporters
    THEN IF Bug = "worker_socket" /\ k = "worker" THEN <<BMainSock>> ELSE <<>>
    ELSE <<IF Bug = "foreman_cc_socks" THEN BCcSocks ELSE BMainSock, BInbox>>
\* The launch's mounts: the profiles are checked once the lane is launched,
\* so that a known bug is a violation with a trace (TLC evaluates an
\* invariant over constants alone once, before the search, and a FALSE one
\* is an error, not a violation).
Launched == mnt.made # <<>>
ProfileMade(k) ==
    (IF k \in Reporters THEN NoSpool(mnt.made) ELSE mnt.made)
    \o SessionBinds(k)
SocketsOf(k) == {x \in SessionSocks : Reachable(ProfileMade(k), x)}

WorkerUp == pst["W"] = "alive"

(***************************************************************************)
(* Foreman: ForemanLaunch (foreman launch builds the Config), then the      *)
(* launcher's Exec: the monitor, init and the payload exist at once, and the *)
(* mounts are made before the payload runs. A launch that fails is not      *)
(* modelled: the launcher's refusal to start a lane when the slots          *)
(* directory is missing is one, and the lane that never ran has no          *)
(* containment property. Its absence is the bug private_gate_slots.         *)
(***************************************************************************)
Launch ==
    /\ fm.st = "idle"
    /\ mnt' = [decl |-> Declared, made |-> ExtraMade \o Declared,
               devs |-> Listed]
    /\ pst' = [p \in Procs |->
        IF p \in {"L", "W"} \/ (p = "I" /\ Isolated) THEN "alive" ELSE "none"]
    /\ fm' = [fm EXCEPT !.st = "running"]
    /\ last' = <<"launch", Declared, ExtraMade \o Declared>>
    /\ UNCHANGED <<rv, sess, io, chk, ops, jb>>

(***************************************************************************)
(* The worker. An attempt costs an operation, whatever its result. Exec and *)
(* read of a name in /tmp that the lane has not made give ENOENT (the host's *)
(* /tmp is not visible); any other name is the host's and exists. The lane  *)
(* may execute any host file: nothing is pinned.                            *)
(***************************************************************************)
Access(ev, p) ==
    /\ ev \in WorkerOps
    /\ WorkerUp /\ ops < MaxOps
    /\ ops' = ops + 1
    /\ last' = <<ev, p, IF Exists(p) THEN "ok" ELSE "ENOENT">>
    /\ UNCHANGED <<rv, mnt, pst, sess, io, chk, fm, jb>>

Exec(p) == Access("exec", p)
Read(p) == Access("read", p)

(***************************************************************************)
(* A guest run (a QEMU guest test with KVM): the worker opens /dev/kvm. The *)
(* device is there when the caller listed it, and the open gives ENOENT     *)
(* when not (the sandbox's /dev is its own). The run opens a device and      *)
(* writes no file: `written` is unchanged, whatever the result.             *)
(***************************************************************************)
GuestRes == IF KvmDevice \in mnt.devs THEN "ok" ELSE "ENOENT"

Guest ==
    /\ "guest" \in WorkerOps
    /\ WorkerUp /\ ops < MaxOps
    /\ io' = [io EXCEPT !.guest = GuestRes]
    /\ ops' = ops + 1
    /\ last' = <<"guest", GuestRes>>
    /\ UNCHANGED <<rv, mnt, pst, sess, chk, fm, jb>>

(***************************************************************************)
(* The Bazel gate (bazel_gate.py): a gate takes one of the host's slots by   *)
(* locking a file in the slots directory, and flock locks inodes, not        *)
(* pathnames (bazel_gate.py:45-46). Only the host's directory, bound into    *)
(* the lane, shows the lane's gate the slots the host's gates hold; a        *)
(* directory in the lane's /tmp tmpfs is another inode. The host's capacity  *)
(* is GateCapacity (bazel_gate.py:35-44: UNITS = 4, a full invocation costs  *)
(* FULL = 2, so 2 full slots) and a gate of the host, outside the lane,      *)
(* holds one. The slot is taken if one is free as the lane's gate sees them. *)
(* Slots are held until the lane ends. A failed write of the gate's file is  *)
(* not modelled: the slots directory is a tmpfs or the rw bind in every      *)
(* configuration, so the write works. Other lanes' gates are on the host     *)
(* side of this: they hold slots in the host's directory like the host's     *)
(* gate.                                                                     *)
(***************************************************************************)
GateCapacity == 2
HostGateHeld == 1
GateSeen == IF Backing("g_slots") = "host" THEN HostGateHeld ELSE 0
GateRes == IF GateSeen + io.slots < GateCapacity THEN "ok" ELSE "busy"

GateSlot ==
    /\ "gate_slot" \in WorkerOps
    /\ WorkerUp /\ ops < MaxOps
    /\ io' = [io EXCEPT
        !.slots = IF GateRes = "ok" THEN @ + 1 ELSE @,
        !.written = IF Backing("g_slots") = "host"
                    THEN @ \cup {"g_slots"} ELSE @,
        !.tmpc = IF Backing("g_slots") = "tmpfs"
                 THEN @ \cup {"g_slots"} ELSE @]
    /\ ops' = ops + 1
    /\ last' = <<"gate_slot", GateRes>>
    /\ UNCHANGED <<rv, mnt, pst, sess, chk, fm, jb>>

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
        !.checkW = IF by = "check" /\ WriteRes(p) = "ok"
                      /\ Backing(p) = "host"
                   THEN @ \cup {p} ELSE @]
    /\ rv' = [rv EXCEPT !.mainBy = IF WriteRes(p) = "ok"
                                       /\ Backing(p) = "host"
                                       /\ p \in MainCheckout
                                    THEN @ \cup {"sandbox"} ELSE @]
    /\ ops' = ops + 1
    /\ last' = <<"write", by, p, WriteRes(p)>>
    /\ UNCHANGED <<mnt, pst, sess, chk, fm, jb>>

\* fork, and setsid for a daemon. A child inherits its parent's session.
Spawn(par, c, s) ==
    /\ "spawn" \in WorkerOps
    /\ par \in {"W", "S1"} /\ c \in {"S1", "S2"} /\ par # c
    /\ pst[par] = "alive" /\ pst[c] = "none"
    /\ pst' = [pst EXCEPT ![c] = "alive"]
    /\ sess' = [sess EXCEPT ![c] = IF s = "own" THEN "own" ELSE sess[par]]
    /\ last' = <<"spawn", par, c, IF s = "own" THEN "own" ELSE sess[par]>>
    /\ UNCHANGED <<rv, mnt, io, chk, fm, ops, jb>>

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
    /\ UNCHANGED <<rv, mnt, pst, sess, io, fm, ops, jb>>

CheckEnd(r) ==
    /\ "check" \in WorkerOps /\ WorkerUp /\ chk.phase = "running"
    /\ chk' = [chk EXCEPT !.phase = "done", !.evidence = {}, !.res = r]
    /\ last' = <<"check_result", r>>
    /\ UNCHANGED <<rv, mnt, pst, sess, io, fm, ops, jb>>

(***************************************************************************)
(* Ends. The payload exits, or the launcher or the payload crashes.         *)
(***************************************************************************)
WorkerExits ==
    /\ "exit" \in WorkerOps /\ WorkerUp
    /\ pst' = [pst EXCEPT !["W"] = "dead"]
    /\ last' = <<"exit", "W", "self">>
    /\ UNCHANGED <<rv, mnt, sess, io, chk, fm, ops, jb>>

Crash(p) ==
    /\ "crash" \in WorkerOps /\ p \in {"L", "W"} /\ pst[p] = "alive"
    /\ pst' = [pst EXCEPT ![p] = "dead"]
    /\ last' = <<"crash", p>>
    /\ UNCHANGED <<rv, mnt, sess, io, chk, fm, ops, jb>>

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
    /\ UNCHANGED <<rv, mnt, sess, io, chk, fm, ops, jb>>

NsZap(p) ==
    /\ Isolated /\ p \in NsOthers /\ pst[p] = "alive"
    /\ pst["I"] \in {"exiting", "dead"}
    /\ pst' = [pst EXCEPT ![p] = "dead"]
    /\ last' = <<"exit", p, "zap">>
    /\ UNCHANGED <<rv, mnt, sess, io, chk, fm, ops, jb>>

InitReaped ==
    /\ Isolated /\ pst["I"] = "exiting"
    /\ \A q \in NsOthers : pst[q] # "alive"
    /\ pst' = [pst EXCEPT !["I"] = "dead"]
    /\ last' = <<"exit", "I", "reaped">>
    /\ UNCHANGED <<rv, mnt, sess, io, chk, fm, ops, jb>>

MonitorExits ==
    /\ pst["L"] = "alive"
    /\ IF Isolated THEN pst["I"] = "dead" ELSE pst["W"] = "dead"
    /\ pst' = [pst EXCEPT !["L"] = "dead"]
    /\ last' = <<"exit", "L", "monitor">>
    /\ UNCHANGED <<rv, mnt, sess, io, chk, fm, ops, jb>>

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
    /\ UNCHANGED <<rv, mnt, pst, sess, io, chk, ops, jb>>

FmKillBegin ==
    /\ fm.st = "running" /\ fm.stop
    /\ fm' = [fm EXCEPT !.st = "killing", !.sent = FALSE,
                        !.stop = (Bug # "kill_lost_on_crash")]
    /\ last' = <<"kill_begin">>
    /\ UNCHANGED <<rv, mnt, pst, sess, io, chk, ops, jb>>

Signalled == IF Isolated THEN {"L"} ELSE {"L", "W", "S1", "S2"}
KillTargets == {p \in Signalled : pst[p] = "alive" /\ sess[p] = "lane"}

FmKillSend ==
    /\ fm.st = "killing" /\ ~fm.sent
    /\ pst' = [p \in Procs |-> IF p \in KillTargets THEN "dead" ELSE pst[p]]
    /\ fm' = [fm EXCEPT !.sent = TRUE]
    /\ last' = <<"kill", KillTargets>>
    /\ UNCHANGED <<rv, mnt, sess, io, chk, ops, jb>>

FmDone ==
    /\ fm.st \in {"running", "killing"}
    /\ \A q \in Watched : pst[q] = "dead"
    /\ fm' = [fm EXCEPT !.st = "done", !.stop = FALSE]
    /\ last' = <<"done">>
    /\ UNCHANGED <<rv, mnt, pst, sess, io, chk, ops, jb>>

FmCrash ==
    /\ fm.st \in {"running", "killing"} /\ fm.crashes < MaxFmCrashes
    /\ fm' = [fm EXCEPT !.st = "down", !.sent = FALSE,
                        !.crashes = @ + 1]
    /\ last' = <<"fm_crash">>
    /\ UNCHANGED <<rv, mnt, pst, sess, io, chk, ops, jb>>

FmRestart ==
    /\ fm.st = "down"
    /\ fm' = [fm EXCEPT !.st = "running"]
    /\ last' = <<"fm_restart">>
    /\ UNCHANGED <<rv, mnt, pst, sess, io, chk, ops, jb>>

(***************************************************************************)
(* The runner (deploy design: docs/plan/notes/lane-containment-deploy-    *)
(* 2026-10-31.md, section 5). The ONLY actor that writes the main          *)
(* checkout and the main repository's .git. The sandbox has them read-only  *)
(* (BMain) and talks to the runner by a spool: it writes a request into     *)
(* incoming/ (BIn, rw) and reads the answer from answers/ (BAns, ro). The   *)
(* runner validates the request (a lane that is a lane, a branch name that *)
(* is one: `valid`), runs main's `merge_lane --check` and, if it passes, the *)
(* merge, or the keep-ref fetch, and writes the answer. One request at a    *)
(* time (one request in the model: the runner is serial). Steps are taken   *)
(* in this order: take (validate), work (check / merge / keep ref / refuse),*)
(* answer. The runner can crash once between any two steps; on restart it    *)
(* looks at main itself (`wrote`) and answers from the truth. The            *)
(* orchestrator (Main) makes no commits to main and has no actor here.      *)
(*                                                                         *)
(* rv.st: none, incoming, taken, worked (verdict decided, answer not yet     *)
(* written), answered, lost (the bug that forgets a taken request).         *)
(* rv.v is the verdict, rv.ans the written answer; rv.wrote that main was   *)
(* written for this request; rv.mainBy who wrote main: "runner", "sandbox". *)
(***************************************************************************)
RunnerCrashMax == 1
RqKinds == {"check", "merge", "keep_ref"}
RqVerdicts == {"none", "granted", "refused"}

Submit(k) ==
    /\ "submit" \in WorkerOps
    /\ WorkerUp /\ rv.st = "none"
    /\ Backing("a_in") = "host" /\ Mode("a_in") = "rw"
    /\ rv' = [rv EXCEPT !.st = "incoming", !.kind = k]
    /\ io' = [io EXCEPT !.written = @ \cup {"a_in"}]
    /\ last' = <<"submit", k>>
    /\ UNCHANGED <<mnt, pst, sess, chk, fm, ops, jb>>

RunnerUp == rv.rn = "up"

RunnerTake(v) ==
    /\ RunnerUp /\ rv.st = "incoming"
    /\ rv' = [rv EXCEPT !.st = "taken", !.valid = v]
    /\ last' = <<"runner_take", v>>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

\* A request that is not valid is refused and runs nothing. The bug
\* refused_request_writes_main fetches before it validates.
RunnerRefuse ==
    /\ RunnerUp /\ rv.st = "taken" /\ ~rv.valid
    /\ rv' = [rv EXCEPT !.st = "worked", !.v = "refused",
                        !.wrote = (Bug = "refused_request_writes_main"),
                        !.mainBy = IF Bug = "refused_request_writes_main"
                                   THEN @ \cup {"runner"} ELSE @]
    /\ last' = <<"runner_refuse">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

\* main's `merge_lane --check`: it changes nothing. A `check` request ends
\* here; a `merge` request goes on to RunnerMerge if it passed.
RunnerCheck(r) ==
    /\ RunnerUp /\ rv.st = "taken" /\ rv.valid
    /\ rv.kind \in {"check", "merge"} /\ rv.chk = "none"
    /\ rv' = [rv EXCEPT
        !.chk = r,
        !.st = IF rv.kind = "check" \/ r = "fail" THEN "worked" ELSE "taken",
        !.v = IF r = "fail" THEN "refused"
              ELSE IF rv.kind = "check" THEN "granted" ELSE "none"]
    /\ last' = <<"runner_check", r>>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

\* The runner owns a checkout at main's tip (design note, 5.4). It runs main's
\* merge_lane there, with DCFS_MAIN_REPO naming it: the lane's branch is
\* fetched into IT (RunnerFetch) and every gate runs against it (RunnerGate,
\* the same code as --check, on the tree the merge lands on; main may have
\* moved since the check). Nothing is written in the main repository until the
\* request has passed everything. Then main is written ONCE, in two steps that
\* a crash can fall between: RunnerPublish (the checked commits are fetched
\* into main, objects only) and RunnerMerge (the fast-forward of its ref and
\* tree). The bug fetch_into_main_first is merge_lane as it is today: it
\* fetches the branch into main BEFORE its gates.
RunnerFetch ==
    /\ RunnerUp /\ rv.st = "taken" /\ rv.valid /\ rv.kind = "merge"
    /\ rv.chk = "pass" /\ ~rv.fetched
    /\ rv' = [rv EXCEPT
        !.fetched = TRUE,
        !.objw = (Bug = "fetch_into_main_first"),
        !.mainBy = IF Bug = "fetch_into_main_first"
                   THEN @ \cup {"runner"} ELSE @]
    /\ last' = <<"runner_fetch">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

RunnerGate(r) ==
    /\ RunnerUp /\ rv.st = "taken" /\ rv.fetched /\ rv.gate = "none"
    /\ rv' = [rv EXCEPT !.gate = r,
                        !.st = IF r = "fail" THEN "worked" ELSE "taken",
                        !.v = IF r = "fail" THEN "refused" ELSE "none"]
    /\ last' = <<"runner_gate", r>>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

\* May the runner write main for this merge? The bug merge_without_check
\* skips the check and the gates.
Publishable ==
    \/ (rv.chk = "pass" /\ rv.gate = "pass")
    \/ (Bug = "merge_without_check" /\ rv.chk = "none")

RunnerPublish ==
    /\ RunnerUp /\ rv.st = "taken" /\ rv.valid /\ rv.kind = "merge"
    /\ Publishable /\ ~rv.objw
    /\ rv' = [rv EXCEPT !.objw = TRUE, !.mainBy = @ \cup {"runner"}]
    /\ last' = <<"runner_publish">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

\* The fast-forward of main's ref and tree: one atomic step recorded in
\* rv.wrote; the answer is a later step (RunnerAnswer), so a crash between
\* the two, or between RunnerPublish and this, is in the model.
RunnerMerge ==
    /\ RunnerUp /\ rv.st = "taken" /\ rv.valid /\ rv.kind = "merge"
    /\ Publishable /\ rv.objw
    /\ rv' = [rv EXCEPT !.st = "worked", !.v = "granted", !.wrote = TRUE]
    /\ last' = <<"runner_merge">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

\* keep_ref (`git -C main fetch LANE B:refs/heads/keep-N`) stores the pack in
\* main before it creates the ref, so a crash falls between the two: they are
\* two steps, RunnerKeepFetch (objects) and RunnerKeepRef (the ref, a
\* create-only update that a restart can retry). The runner validated that
\* keep-N does not exist before it takes the request (`valid`).
RunnerKeepFetch ==
    /\ RunnerUp /\ rv.st = "taken" /\ rv.valid /\ rv.kind = "keep_ref"
    /\ ~rv.objw
    /\ rv' = [rv EXCEPT !.objw = TRUE, !.mainBy = @ \cup {"runner"}]
    /\ last' = <<"runner_keep_fetch">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

RunnerKeepRef ==
    /\ RunnerUp /\ rv.st = "taken" /\ rv.valid /\ rv.kind = "keep_ref"
    /\ rv.objw
    /\ rv' = [rv EXCEPT !.st = "worked", !.v = "granted", !.wrote = TRUE]
    /\ last' = <<"runner_keep_ref">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

RunnerAnswer ==
    /\ RunnerUp /\ rv.st = "worked"
    /\ rv' = [rv EXCEPT !.st = "answered", !.ans = rv.v]
    /\ last' = <<"runner_answer", rv.v>>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

(***************************************************************************)
(* A stated simplification: RunnerCrash needs a request in flight          *)
(* (incoming, taken or worked). A crash with none (st "none") or with the    *)
(* request answered (st "answered") is equivalent to stuttering, because    *)
(* the runner holds no state of its own but the spool: with no request there *)
(* is no file for the crash to leave half written (a requester writes       *)
(* incoming/ by temp file and rename, and the runner ignores a temp file), *)
(* and an answered request's answer is already renamed into answers/, so    *)
(* RunnerRestart changes nothing for it (it keeps st and v). What this      *)
(* leaves out is a crash during the runner's cleanup of an answered request *)
(* (moving work/ aside) or while it brings its own checkout to main's tip;  *)
(* both are claims about the code, not about this model: the restart must   *)
(* look at answers/ID.json before acting on a work/ entry, and the checkout *)
(* is reset to main's tip at the start of every request. More claims on the *)
(* code, each with a red test in the code step: the runner's checkout is a  *)
(* separate clone, never a `git worktree` of main (a worktree shares main's *)
(* object store, so RunnerFetch would write main); the fast-forward of main *)
(* (`git merge --ff-only`) is retryable after a crash, with no partly       *)
(* updated tree or index.lock left; and the restart decides that a request  *)
(* was published from a durable record in work/, not from the presence of   *)
(* objects in main (a keep_ref of the same branch puts the same objects     *)
(* there). Without the guard `all_ops` multiplies its state space by the    *)
(* runner's up/down cycle for no behavior.                                  *)
(***************************************************************************)
RunnerCrash ==
    /\ RunnerUp /\ rv.nc < RunnerCrashMax
    /\ rv.st \in {"incoming", "taken", "worked"}
    /\ rv' = [rv EXCEPT !.rn = "down", !.nc = @ + 1]
    /\ last' = <<"runner_crash">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

\* A restart answers every request it had taken from main's own state. If the
\* merge's objects are in main but its fast-forward is not (a crash between
\* RunnerPublish and RunnerMerge), it completes the fast-forward, which is
\* retryable because the gates passed, and grants; if main is untouched it
\* refuses (re-submit): a `check` request, which writes nothing, is refused too
\* and the requester asks again. The bug restart_forgets_taken
\* drops the request; restart_refuses_merged refuses a request whose merge had
\* been published.
Completes == rv.objw /\ ~rv.wrote /\ rv.kind \in {"merge", "keep_ref"}
             /\ Bug # "restart_refuses_merged"
RunnerRestart ==
    /\ rv.rn = "down"
    /\ rv' = [rv EXCEPT
        !.rn = "up",
        !.st = IF rv.st \notin {"taken", "worked"} THEN rv.st
               ELSE IF Bug = "restart_forgets_taken" THEN "lost"
               ELSE "worked",
        !.wrote = rv.wrote \/ (rv.st \in {"taken", "worked"} /\ Completes),
        !.recov = rv.recov \/ (rv.st \in {"taken", "worked"} /\ Completes),
        !.v = IF rv.st \notin {"taken", "worked"} THEN rv.v
              ELSE IF Bug = "restart_refuses_merged"
                      /\ (rv.wrote \/ rv.objw) THEN "refused"
              ELSE IF rv.wrote \/ Completes THEN "granted"
              ELSE "refused"]
    /\ last' = <<"runner_restart">>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, jb>>

RunnerWork ==
    \/ \E v \in BOOLEAN : RunnerTake(v)
    \/ RunnerRefuse \/ (\E r \in {"pass", "fail"} : RunnerCheck(r))
    \/ RunnerFetch \/ (\E r \in {"pass", "fail"} : RunnerGate(r))
    \/ RunnerPublish \/ RunnerMerge \/ RunnerKeepFetch \/ RunnerKeepRef
    \/ RunnerAnswer

(***************************************************************************)
(* The callers' actions (the values above: Callers, JobStates, CallerLane,  *)
(* JobRes). Dispatch is the caller asking for a job's run; JobAnswer is the *)
(* sandbox's answer at the start of the run (foreman.py lane_sandbox_flags, *)
(* a refusal before setup_git_branch touches the lane, deploy note, item    *)
(* 16): a lane checkout is accepted and the job runs; the main checkout is  *)
(* refused, exit 2, nothing started (item 14; foreman_test                  *)
(* test_a_run_on_the_main_checkout_is_refused_and_leaves_it_alone). A job   *)
(* that ran is abstract: the containment of the run itself is Launch and    *)
(* the worker's actions above. The two are enabled only when WorkerOps has  *)
(* "dispatch", so the configurations above do not change; they are not      *)
(* worker operations (the caller is outside the lane): they cost no op and  *)
(* are taken when the worker is gone.                                       *)
(*                                                                         *)
(* jb is per caller: idle, asked (dispatched, the answer pending), ran,     *)
(* refused. A caller dispatches again once its job ran or was refused (a    *)
(* cron line fires again; a sweep refused today is scheduled again          *)
(* tomorrow), so a bug whose refusal never clears is a behavior of the      *)
(* model, not one dispatch.                                                 *)
(*                                                                         *)
(* The five callers of 2026-11-04, and the two of S7 (foreman_dispatch,    *)
(* the host-side dispatch that starts a run a sandboxed foreman's turn     *)
(* asked for; subforeman, a sub-foreman's turn), are in                    *)
(* README-lane-containment.md, "Callers" (the table, the lane each passes, *)
(* the rule). The sweep is the one with a known bug:                       *)
(* tools/agents/sweeps.py run_foreman's job passed config.repo, the main   *)
(* checkout, before main's fix (the regression of S4; the bug              *)
(* sweep_lane_main); today warm_lane gives it lanes/lane-sweeps.           *)
(***************************************************************************)
Dispatch(c) ==
    /\ "dispatch" \in WorkerOps
    /\ jb[c] \in {"idle", "ran", "refused"}
    /\ jb' = [jb EXCEPT ![c] = "asked"]
    /\ last' = <<"dispatch", c>>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, rv>>

JobAnswer(c) ==
    /\ "dispatch" \in WorkerOps
    /\ jb[c] = "asked"
    /\ jb' = [jb EXCEPT ![c] = JobRes(c)]
    /\ last' = <<"job_answer", c, JobRes(c)>>
    /\ UNCHANGED <<mnt, pst, sess, io, chk, fm, ops, rv>>

CallerWork == \E c \in Callers : Dispatch(c) \/ JobAnswer(c)

Next ==
    \/ Launch
    \/ \E p \in Paths : Exec(p) \/ Read(p)
    \/ GateSlot
    \/ Guest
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
    \/ \E k \in RqKinds : Submit(k)
    \/ RunnerWork \/ RunnerCrash \/ RunnerRestart
    \/ CallerWork

Spec == Init /\ [][Next]_vars

(***************************************************************************)
(* Fairness (the environment of the intent liveness). Before a stop was    *)
(* asked for, the worker exits or the stop comes; the kernel's steps and   *)
(* the foreman's are taken. Nothing makes the worker exit once the stop    *)
(* was asked for: only the kill ends a worker that hangs. Crashes and the  *)
(* worker's file operations have no fairness, and neither has a caller's   *)
(* dispatch: a caller that stops dispatching asks for nothing, and         *)
(* EveryDispatchedJobRuns needs only the answer's.                         *)
(***************************************************************************)
Fairness ==
    /\ WF_liveVars(~fm.asked /\ (WorkerExits \/ FmAsk))
    /\ WF_liveVars(InitExits) /\ WF_liveVars(InitReaped)
    /\ WF_liveVars(MonitorExits)
    /\ \A p \in NsOthers : WF_liveVars(NsZap(p))
    /\ WF_liveVars(FmKillBegin) /\ WF_liveVars(FmKillSend)
    /\ WF_liveVars(FmDone) /\ WF_liveVars(FmRestart)
    /\ WF_liveVars(RunnerWork) /\ WF_liveVars(RunnerRestart)
    /\ \A c \in Callers : WF_liveVars(JobAnswer(c))

LiveSpec == Spec /\ Fairness

Dead(p) == pst[p] \notin {"alive", "exiting"}

\* A launched lane's worker runs to completion or is killed.
RanOrKilled == (fm.st # "idle") ~> (pst["W"] = "dead")
\* After a stop was asked for, every process of the lane dies, whatever the
\* foreman's crashes.
KilledThenDead == fm.asked ~> (\A p \in Procs : Dead(p))
\* A submitted request is answered, granted or refused, whatever the runner's
\* crash.
EveryRequestAnswered == (rv.st # "none") ~> (rv.st = "answered")
\* Every job a caller dispatched eventually runs: the sandbox accepted the
\* lane it passed. A foreman's turn is such a job (the callers
\* foreman_dispatch and subforeman), so every dispatched turn runs. A job
\* whose lane is the main checkout is refused and never runs, whatever the
\* caller re-dispatches (the sweep that passed the main checkout,
\* 2026-11-04). With Bug = "none" it holds by definition (the
\* lane is the constant "lane", JobRes is "ran", WF(JobAnswer) does the
\* rest), so a pass proves nothing about the callers: the check that does
\* the work is trace_lane_sweep_main_lane_test, which rejects a dispatch
\* whose lane is the main checkout.
EveryDispatchedJobRuns ==
    \A c \in Callers : (jb[c] = "asked") ~> (jb[c] = "ran")

(***************************************************************************)
(* The safety properties.                                                   *)
(***************************************************************************)
RwFiles == UNION {Under[mnt.decl[i][1]] :
                  i \in {j \in 1..Len(mnt.decl) : mnt.decl[j][2] = "rw"}}

\* Every host file written is in the lane, or under a declared rw bind (the
\* Bazel cache, the disk cache, the gate slots).
WritesOnlyDeclared == io.written \subseteq LaneTree \cup RwFiles
\* Nothing in the main checkout or another lane's tree is written.
NoCrossWrite == io.written \cap (MainCheckout \cup OtherLaneTree) = {}
\* A check's writes are never in the files its evidence depends on.
ScratchOutsideEvidence == io.checkW \cap chk.evidence = {}
\* When the foreman has recorded the lane done, no process of it is alive.
KillEndsAll == fm.st = "done" => \A p \in Procs : Dead(p)
\* The host's gate capacity holds across the host's gates and the lane's: the
\* lane's gate shares the host's slots directory.
GateCapacityShared == HostGateHeld + io.slots <= GateCapacity
\* Nothing but the runner writes the main checkout or the main repository.
MainWrittenOnlyByRunner == rv.mainBy \subseteq {"runner"}
\* The runner writes main for a merge request only after main's --check and the
\* gates it runs again in its own checkout passed.
MergeOnlyAfterCheck ==
    ((rv.wrote \/ rv.objw) /\ rv.kind = "merge")
        => (rv.chk = "pass" /\ rv.gate = "pass")
\* A request the runner refused left the main repository byte for byte as it
\* was: no object, no FETCH_HEAD, no ref, no working-tree file.
RefusedRequestLeavesMainUnchanged ==
    (rv.v = "refused") => (~rv.wrote /\ ~rv.objw)
\* The sandbox did not write answers/: an answer is the runner's.
AnswersWrittenOnlyByRunner == io.written \cap SpoolAns = {}

\* No sandboxed process reaches the user systemd or D-Bus (S8), through any
\* agent's launch profile.
NoUserSystemdFromSandbox ==
    Launched =>
        \A a \in Agents : Sandboxed(a) => ~Reachable(ProfileMade(a[1]), UserBus)
\* Every agent but Main's session is sandboxed, on every harness; Main's is
\* not (the exemption).
AllAgentsSandboxedExceptMain ==
    Launched => \A a \in Agents : Sandboxed(a) <=> a # MainSession
\* A worker or a review has no session socket and cannot write an inbox: it
\* reports through its run's output.
WorkersHaveNoSessionSocket ==
    Launched =>
        \A k \in Reporters :
            SocketsOf(k) = {} /\ ~WritableIn(ProfileMade(k), Inbox)
\* A foreman's (and a sub-foreman's) one route to Main is Main's socket.
ForemanOneRouteToMain ==
    Launched => \A k \in Coordinators : SocketsOf(k) = {MainSock}
\* A foreman reaches another foreman through the inbox, and through no
\* session socket.
ForemanToForemanInboxOnly ==
    Launched =>
        \A k \in Coordinators :
            OtherSock \notin SocketsOf(k) /\ WritableIn(ProfileMade(k), Inbox)

\* A guest the worker starts is not refused for want of the device: the caller
\* listed it. (A guest run that has not happened leaves `guest` at "none".)
WorkerGuestPossible == io.guest # "ENOENT"
\* A modelling assumption, not a check of the launcher: the device is none of
\* the trees a worker may write, and using it records no write. KvmDevice is
\* outside `Paths` by definition, TypeOK keeps io.written inside `Paths` and
\* Guest leaves `written` unchanged, so this cannot fail. What it states is
\* checked elsewhere: WritesOnlyDeclared and NoCrossWrite, with "guest" in the
\* WorkerOps of MC_lane_containment.cfg, check that a guest run writes nothing;
\* whether the bind widens a path is outside the model (Write ignores
\* mnt.devs) and is shown by the launcher's
\* (lane_sandbox.cc:ResolveDevice takes only a character device below /dev/,
\* and BuildBwrapArgv binds it with the strict --dev-bind after bubblewrap's
\* own --dev /dev) and the guest test's
\* (lane_sandbox_guest_test.cc:ForemansFlagsMakeMainReadOnlyAndTheLaneWritable:
\* EROFS for main, its .git and another lane under foreman's flags, which
\* include --devices=/dev/kvm).
KvmWidensNoWritablePath ==
    /\ mnt.devs \cap (LaneTree \cup RwFiles \cup MainCheckout
                      \cup OtherLaneTree) = {}
    /\ io.written \cap mnt.devs = {}

(***************************************************************************)
(* Witnesses that the good path is reachable (fail-no-answer: a control that *)
(* passes because it cannot do the thing is no answer). Each says the thing *)
(* never happens, and its configuration expects TLC to find that it does,   *)
(* with Bug = "none".                                                       *)
(***************************************************************************)
\* A guest run with the device is not refused.
ReachGuestRun == io.guest # "ok"
ReachLaneWrite == "l_src" \notin io.written
\* A nested Bazel's write to the disk cache, a declared rw bind, reaches the
\* host.
ReachSharedCacheWrite == "c_disk" \notin io.written
ReachCheckScratchWrite == "l_scr" \notin io.checkW
ReachDaemonKilled ==
    ~(fm.asked /\ fm.st = "done" /\ sess["S1"] = "own" /\ pst["S1"] = "dead")
\* The host holds one slot and the lane's gate takes the last free one.
ReachGateAtCapacity == HostGateHeld + io.slots < GateCapacity
\* The worker tries the main checkout and the read-only bind d_main refuses.
\* Reads `last`: the configuration has no VIEW.
ReachMainWriteRefused == last # <<"write", "worker", "m_src", "EROFS">>
\* The same for main's .git (a fetch writes there).
ReachMainGitWriteRefused == last # <<"write", "worker", "m_git", "EROFS">>
\* A merge is granted and written; a request is refused with main unchanged;
\* a request is answered after the runner crashed.
ReachMergeGranted == ~(rv.st = "answered" /\ rv.ans = "granted"
                       /\ rv.kind = "merge" /\ rv.wrote)
ReachRefusedUnchanged == ~(rv.st = "answered" /\ rv.ans = "refused"
                           /\ ~rv.wrote)
ReachAnsweredAfterCrash == ~(rv.st = "answered" /\ rv.nc = 1)
\* A request answered granted after a crash: the restart found main written.
ReachGrantedAfterRestart == ~(rv.st = "answered" /\ rv.nc = 1
                              /\ rv.kind = "merge"
                              /\ rv.wrote /\ rv.ans = "granted")
\* A merge refused after its fetch into the runner's checkout: main is
\* untouched.
ReachRefusedAfterFetch == ~(rv.st = "answered" /\ rv.ans = "refused"
                            /\ rv.fetched /\ ~rv.wrote /\ ~rv.objw)
\* A crash between RunnerPublish and RunnerMerge: the restart completes the
\* fast-forward and the request is granted.
ReachRestartCompletedMerge == ~(rv.st = "answered" /\ rv.ans = "granted"
                                /\ rv.kind = "merge" /\ rv.recov)
\* The same for a keep-ref: the objects are in main, the restart makes the ref.
ReachRestartCompletedKeepRef == ~(rv.st = "answered" /\ rv.ans = "granted"
                                  /\ rv.kind = "keep_ref" /\ rv.recov)
\* The sandbox tries answers/ and the read-only bind refuses (EROFS).
ReachAnswersWriteRefused == last # <<"write", "worker", "a_ans", "EROFS">>
ReachKeepRefGranted == ~(rv.st = "answered" /\ rv.ans = "granted"
                         /\ rv.kind = "keep_ref")
\* The lane is launched, so the agents' properties (NoUserSystemdFromSandbox
\* and the four after it) are checked on mounts Launch made.
ReachLaneLaunched == ~Launched

TypeOK ==
    \* The good list, and one more only under run_user_bound, which declares
    \* an extra bind; every other configuration keeps Len(GoodDeclared). The
    \* mounts made are the declared binds and the extra mounts of ExtraMade
    \* (undeclared_rw_bind makes one).
    /\ Len(mnt.decl) <= DeclBound
    /\ Len(mnt.made) <= DeclBound + Len(ExtraMade)
    /\ mnt.devs \subseteq {KvmDevice}
    /\ \A i \in 1..Len(mnt.decl) :
        mnt.decl[i][1] \in Roots /\ mnt.decl[i][2] \in {"ro", "rw"}
    /\ \A i \in 1..Len(mnt.made) :
        mnt.made[i][1] \in Roots /\ mnt.made[i][2] \in {"ro", "rw"}
    /\ pst \in [Procs -> {"none", "alive", "exiting", "dead"}]
    /\ sess \in [Procs -> {"lane", "own"}]
    /\ io.written \subseteq Paths /\ io.tmpc \subseteq Paths
    /\ io.checkW \subseteq Paths /\ io.slots \in 0..MaxOps
    /\ io.guest \in {"none", "ok", "ENOENT"}
    /\ chk.phase \in {"idle", "running", "done"}
    /\ chk.scratch \in ScratchDirs \cup {"none"}
    /\ chk.evidence \subseteq EvidenceTree
    /\ chk.res \in {"none", "pass", "fail"}
    /\ fm.st \in {"idle", "running", "killing", "down", "done"}
    /\ fm.sent \in BOOLEAN /\ fm.stop \in BOOLEAN /\ fm.asked \in BOOLEAN
    /\ fm.crashes \in 0..MaxFmCrashes
    /\ ops \in 0..MaxOps
    /\ rv.st \in {"none", "incoming", "taken", "worked", "answered", "lost"}
    /\ rv.kind \in RqKinds \cup {"none"} /\ rv.valid \in BOOLEAN
    /\ rv.chk \in {"none", "pass", "fail"}
    /\ rv.v \in RqVerdicts /\ rv.ans \in RqVerdicts
    /\ rv.wrote \in BOOLEAN /\ rv.rn \in {"up", "down"}
    /\ rv.objw \in BOOLEAN /\ rv.recov \in BOOLEAN
    /\ rv.fetched \in BOOLEAN /\ rv.gate \in {"none", "pass", "fail"}
    /\ rv.nc \in 0..RunnerCrashMax
    /\ rv.mainBy \subseteq {"runner", "sandbox"}
    /\ jb \in [Callers -> JobStates]
=============================================================================
