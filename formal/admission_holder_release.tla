\* SPDX-License-Identifier: MIT
------------------- MODULE admission_holder_release -------------------
(* F1202: a reservation the waiting set reserved is the work of the      *)
(* process that holds it (its holder, the starter). The starter launches *)
(* the job, a foreman.py process whose argv carries --reservation-id K,  *)
(* as tools/agents/admission.py:running_models reads it, and exits; its  *)
(* job runs on with K. Admission's release of dead holders               *)
(* (tools/agents/admission_reservations.py:Ledger.release_dead) runs in  *)
(* the ledger's lock, but the processes it reads are outside it: the     *)
(* starter may launch, and exit, between two of its reads. It fails a    *)
(* reservation whose holder is dead and whose key no running job carries *)
(* (tools/agents/admission.py:started_keys reads /proc, where a job      *)
(* carries K only once it has exec'd foreman.py; a forked child still    *)
(* runs the starter's program). The scan is not one read: it lists the   *)
(* pids, then reads each one's command line, and a process that exits   *)
(* in between is not seen.                                               *)
(*                                                                       *)
(* The design reads the holders, then the running jobs, and relies on    *)
(* one obligation of the starter: it does not exit between the fork of   *)
(* its job and the job's exec. subprocess.Popen meets it, since it       *)
(* returns only once the child has exec'd or failed to (CPython v3.12.3, *)
(* Lib/subprocess.py, Popen._execute_child for POSIX: "Wait for exec to  *)
(* fail or succeed"); a shell's `&` followed by the shell's exit does    *)
(* not. With it, a holder seen dead launches nothing after, so a job it  *)
(* launched is running at the scan or has ended.                         *)
(*                                                                       *)
(* F1100 plan item 3's starter starts a launch with --detach (as         *)
(* tools/agents/deferred_launch.py:start_again does a record), so the    *)
(* job is a relay of two processes, each carrying K: the foreman it      *)
(* starts (process 1) launches the detached run (process 2,              *)
(* tools/agents/foreman.py:launch_detached, a Popen) and exits. The      *)
(* starter then waits for process 1 to exit before it exits itself, an   *)
(* obligation of the same kind as the first: a holder seen dead has no   *)
(* relay in flight, so the job is process 2, running at the scan's list  *)
(* or ended.                                                             *)
(*                                                                       *)
(* Variant "holdersFirst" is the design with a job of one process, and   *)
(* "relay" the design with the relay. "scanFirst" reads the running      *)
(* jobs first: a launch and the starter's exit between the two reads     *)
(* fail the reservation of a running job, whose charge is then lost.     *)
(* "exitBeforeExec" reads the holders first but lets the starter exit    *)
(* between fork and exec: the holder is read dead, the scan misses the   *)
(* job not yet exec'd, and the job then runs with its reservation        *)
(* failed. "relayNoWait" is the relay with a starter that does not wait  *)
(* for process 1: the holder is read dead, the scan lists process 1      *)
(* before process 2 is forked, process 1 hands over and exits before its *)
(* command line is read, and process 2 runs with its reservation failed. *)
(* One reservation K and one releaser are enough for all of them.        *)
EXTENDS Naturals
CONSTANTS Variant
VARIABLES alive, proc, res, pc, seenDead, listed, seenStarted
vars == <<alive, proc, res, pc, seenDead, listed, seenStarted>>
ASSUME Variant \in {"holdersFirst", "relay", "scanFirst", "exitBeforeExec",
                    "relayNoWait"}
Relay == Variant \in {"relay", "relayNoWait"}
(* The job's processes: 1, the one the starter starts, and 2, the one    *)
(* process 1 hands the job to when it relays.                            *)
Procs == IF Relay THEN {1, 2} ELSE {1}
Last == IF Relay THEN 2 ELSE 1
(* alive: the holder process. proc[i]: "none", "forked" (a child that    *)
(* has not exec'd foreman.py yet), "running" (it carries K) or "gone".   *)
(* res: K in the ledger, "held", "completed" (its job ended and          *)
(* reported) or "failed" (released). pc: the releaser's place; seenDead, *)
(* listed (the pids the scan listed) and seenStarted what it has read so *)
(* far.                                                                  *)
Init == /\ alive = TRUE /\ proc = [i \in {1, 2} |-> "none"] /\ res = "held"
        /\ pc = "idle" /\ seenDead = FALSE /\ listed = {}
        /\ seenStarted = FALSE
Running == \E i \in Procs : proc[i] = "running"
(* The starter launches the job it reserved in two steps: Fork, then the *)
(* child's Exec, after which the child is a foreman.py process whose     *)
(* argv carries --reservation-id K, as                                   *)
(* tools/agents/admission.py:running_models reads it: the first step at  *)
(* which the scan can see K. The starter does not read the ledger again  *)
(* first: its reservation is its own.                                    *)
Fork == /\ alive /\ proc[1] = "none" /\ proc' = [proc EXCEPT ![1] = "forked"]
        /\ UNCHANGED <<alive, res, pc, seenDead, listed, seenStarted>>
Exec(i) == /\ i \in Procs /\ proc[i] = "forked"
           /\ proc' = [proc EXCEPT ![i] = "running"]
           /\ UNCHANGED <<alive, res, pc, seenDead, listed, seenStarted>>
(* A relay: process 1 forks process 2, and exits once Popen returns,     *)
(* after process 2's exec.                                               *)
Hand == /\ Relay /\ proc[1] = "running" /\ proc[2] = "none"
        /\ proc' = [proc EXCEPT ![2] = "forked"]
        /\ UNCHANGED <<alive, res, pc, seenDead, listed, seenStarted>>
HandEnd == /\ Relay /\ proc[1] = "running" /\ proc[2] = "running"
           /\ proc' = [proc EXCEPT ![1] = "gone"]
           /\ UNCHANGED <<alive, res, pc, seenDead, listed, seenStarted>>
(* The starter exits, after its launch or without one. The design's      *)
(* obligations: not between its fork and process 1's exec                *)
(* ("exitBeforeExec" breaks it), and with a relay not before process 1   *)
(* has exited ("relayNoWait" breaks it).                                 *)
Exit == /\ alive
        /\ proc[1] # "forked" \/ Variant = "exitBeforeExec"
        /\ ~Relay \/ proc[1] \in {"none", "gone"} \/ Variant = "relayNoWait"
        /\ alive' = FALSE
        /\ UNCHANGED <<proc, res, pc, seenDead, listed, seenStarted>>
(* The job ends and completes K (reservation-complete). A reservation    *)
(* already failed is not found: its charge is lost.                      *)
End == /\ proc[Last] = "running"
       /\ proc' = [proc EXCEPT ![Last] = "gone"]
       /\ res' = IF res = "held" THEN "completed" ELSE res
       /\ UNCHANGED <<alive, pc, seenDead, listed, seenStarted>>
(* The releaser's reads: the holders, and the scan, which lists the pids *)
(* that exist and then reads each one's command line.                    *)
ReadHolders == /\ seenDead' = ~alive
               /\ UNCHANGED <<listed, seenStarted>>
List == /\ listed' = {i \in Procs : proc[i] \in {"forked", "running"}}
        /\ seenStarted' = FALSE /\ UNCHANGED seenDead
ReadOne(i) == /\ seenStarted' = (seenStarted \/ (i \in listed
                                                 /\ proc[i] = "running"))
              /\ UNCHANGED <<seenDead, listed>>
(* The releaser's places, in the variant's order: "scanFirst" lists and  *)
(* reads the pids before it reads the holders.                           *)
Order == IF Variant = "scanFirst"
         THEN <<"list", "read1", "read2", "holders">>
         ELSE <<"holders", "list", "read1", "read2">>
Step(n) == /\ pc = IF n = 1 THEN "idle" ELSE Order[n - 1]
           /\ pc' = Order[n]
           /\ CASE Order[n] = "holders" -> ReadHolders
                [] Order[n] = "list" -> List
                [] Order[n] = "read1" -> ReadOne(1)
                [] Order[n] = "read2" -> ReadOne(2)
           /\ UNCHANGED <<alive, proc, res>>
Release == /\ pc = Order[4] /\ pc' = "idle"
           /\ res' = IF res = "held" /\ seenDead /\ ~seenStarted
                     THEN "failed" ELSE res
           /\ UNCHANGED <<alive, proc, seenDead, listed, seenStarted>>
Releaser == (\E n \in 1..4 : Step(n)) \/ Release
Next == Fork \/ (\E i \in {1, 2} : Exec(i)) \/ Hand \/ HandEnd \/ Exit
        \/ End \/ Releaser
(* The releaser runs on events; the model lets it run again and again.   *)
Spec == /\ Init /\ [][Next]_vars /\ WF_vars(Releaser)
TypeOK == /\ alive \in BOOLEAN
          /\ proc \in [{1, 2} -> {"none", "forked", "running", "gone"}]
          /\ res \in {"held", "completed", "failed"}
          /\ pc \in {"idle", "holders", "list", "read1", "read2"}
          /\ seenDead \in BOOLEAN /\ listed \subseteq {1, 2}
          /\ seenStarted \in BOOLEAN
(* A running job's reservation is never released: its slot and charge    *)
(* stay counted until it completes.                                      *)
RunningKept == Running => res # "failed"
(* The release still happens: the reservation of a holder that died      *)
(* with no job launched is released, so it holds no slot or charge for   *)
(* good.                                                                 *)
DeadReleased == (~alive /\ proc[1] = "none") ~> (res = "failed")
=======================================================================
