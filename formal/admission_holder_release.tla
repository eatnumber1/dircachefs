\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE admission_holder_release -------------------
(* F1202: Ledger.release_dead (tools/agents/admission_reservations.py)   *)
(* fails a reservation whose holder is dead and whose key K no running   *)
(* foreman.py carries (admission.py:started_keys). It runs in the        *)
(* ledger's lock, but the processes it reads are outside it: the starter *)
(* may launch its job, and exit, between two of its reads. The argument  *)
(* and the starter's obligations are in                                  *)
(* docs/plan/notes/f1100-waiting-set.md,                                 *)
(* "A dead holder's release reads the holders first".                    *)
(*                                                                       *)
(* Variants: "holdersFirst", the design, with a job of one process;      *)
(* "relay", the design for F1100's starter, whose foreman stamps itself  *)
(* as K's holder, launches a detached run and exits; "scanFirst" reads   *)
(* the jobs first; "exitBeforeExec" lets the starter exit between fork   *)
(* and exec; "relayNoWait" is the relay with no stamp and a starter that *)
(* does not wait; "unwindRelease" is the relay with a starter that,      *)
(* unwinding, fails the key of its start in flight itself; "forkUnseen"  *)
(* is the relay with a scan that does not see process 2 forked and not   *)
(* yet exec'd; "noStamp" is the relay with no stamp. The last six fail   *)
(* the reservation of a running job.                                     *)
EXTENDS Naturals
CONSTANTS Variant
VARIABLES alive, holder, proc, res, pc, seenDead, listed, seenStarted
vars == <<alive, holder, proc, res, pc, seenDead, listed, seenStarted>>
ASSUME Variant \in {"holdersFirst", "relay", "scanFirst", "exitBeforeExec",
                    "relayNoWait", "unwindRelease", "forkUnseen", "noStamp"}
Relay == Variant \in {"relay", "relayNoWait", "unwindRelease", "forkUnseen",
                      "noStamp"}
Stamps == Variant \in {"relay", "unwindRelease", "forkUnseen"}
(* The job's processes: 1, the one the starter starts, and 2, the one    *)
(* process 1 hands the job to when it relays.                            *)
Procs == IF Relay THEN {1, 2} ELSE {1}
Last == IF Relay THEN 2 ELSE 1
(* alive: the starter. holder: K's holder in the ledger, "starter" or    *)
(* "F" (process 1, once it has stamped itself). proc[i]: "none",         *)
(* "forked" (a child that has not exec'd foreman.py yet), "running" (it  *)
(* carries K) or "gone". res: K in the ledger, "held", "completed" (its  *)
(* job ended and reported) or "failed" (released). pc: the releaser's    *)
(* place; seenDead, listed (the pids the scan listed) and seenStarted    *)
(* what it has read so far.                                              *)
Init == /\ alive = TRUE /\ holder = "starter"
        /\ proc = [i \in {1, 2} |-> "none"] /\ res = "held"
        /\ pc = "idle" /\ seenDead = FALSE /\ listed = {}
        /\ seenStarted = FALSE
Running == proc[Last] = "running"
(* The starter launches the job it reserved in two steps: Fork, then the *)
(* child's Exec, after which the child is a foreman.py process whose     *)
(* argv carries --reservation-id K, as                                   *)
(* tools/agents/admission.py:running_models reads it: the first step at  *)
(* which the scan can see K. The code's starter first reads the launch   *)
(* object K's reservation keeps (deferred_launch.py:_start_reserved), a  *)
(* read that changes nothing, which the model abstracts.                 *)
Fork == /\ alive /\ proc[1] = "none" /\ proc' = [proc EXCEPT ![1] = "forked"]
        /\ UNCHANGED <<alive, holder, res, pc, seenDead, listed, seenStarted>>
Exec(i) == /\ i \in Procs /\ proc[i] = "forked"
           /\ proc' = [proc EXCEPT ![i] = "running"]
           /\ UNCHANGED <<alive, holder, res, pc, seenDead, listed,
                          seenStarted>>
(* A relay: process 1 stamps itself as K's holder (admission.py          *)
(* reservation-hold), in the ledger's lock, so never inside the          *)
(* releaser's reads, which hold it. If K is no longer held, a release    *)
(* having found the starter dead before process 1 carried K, process 1   *)
(* exits and starts nothing. Then it forks process 2, and exits once     *)
(* Popen returns, after process 2's exec.                                *)
Stamp == /\ Stamps /\ proc[1] = "running" /\ proc[2] = "none"
         /\ holder = "starter" /\ pc = "idle"
         /\ IF res = "held"
            THEN holder' = "F" /\ UNCHANGED proc
            ELSE proc' = [proc EXCEPT ![1] = "gone"] /\ UNCHANGED holder
         /\ UNCHANGED <<alive, res, pc, seenDead, listed, seenStarted>>
Hand == /\ Relay /\ proc[1] = "running" /\ proc[2] = "none"
        /\ Stamps => holder = "F"
        /\ proc' = [proc EXCEPT ![2] = "forked"]
        /\ UNCHANGED <<alive, holder, res, pc, seenDead, listed, seenStarted>>
HandEnd == /\ Relay /\ proc[1] = "running" /\ proc[2] = "running"
           /\ proc' = [proc EXCEPT ![1] = "gone"]
           /\ UNCHANGED <<alive, holder, res, pc, seenDead, listed,
                          seenStarted>>
(* The starter is interrupted while it waits for process 1               *)
(* (start_admitted's unwind): subprocess.run sends process 1 SIGKILL,    *)
(* and on a KeyboardInterrupt waits for it only briefly, so the starter  *)
(* may exit before process 1 is reaped, and process 1 may die with       *)
(* process 2 forked and not yet exec'd. A killed process forks nothing   *)
(* after. "unwindRelease" also fails K here, as reservation-failed of    *)
(* the start in flight did.                                              *)
Kill == /\ Relay /\ Variant # "relayNoWait" /\ alive /\ proc[1] = "running"
        /\ proc' = [proc EXCEPT ![1] = "gone"]
        /\ res' = IF Variant = "unwindRelease" /\ res = "held"
                  THEN "failed" ELSE res
        /\ UNCHANGED <<alive, holder, pc, seenDead, listed, seenStarted>>
(* The starter exits, after its launch or without one. The design's      *)
(* obligations: not between its fork and process 1's exec                *)
(* ("exitBeforeExec" breaks it), and with a relay not before process 1   *)
(* has exited ("relayNoWait" breaks it).                                 *)
Exit == /\ alive
        /\ proc[1] # "forked" \/ Variant = "exitBeforeExec"
        /\ ~Relay \/ proc[1] \in {"none", "gone"} \/ Variant = "relayNoWait"
        /\ alive' = FALSE
        /\ UNCHANGED <<holder, proc, res, pc, seenDead, listed, seenStarted>>
(* The starter dies at any step without killing process 1: a SIGTERM,    *)
(* which deferred_launch.py does not handle and the sweep's own unit,    *)
(* with KillMode=process, sends to the starter alone, a SIGKILL, or a    *)
(* KeyboardInterrupt inside Popen.__init__ after the fork.               *)
Die == /\ Relay /\ alive /\ alive' = FALSE
       /\ UNCHANGED <<holder, proc, res, pc, seenDead, listed, seenStarted>>
(* The job ends and completes K (reservation-complete). A reservation    *)
(* already failed is not found: its charge is lost.                      *)
End == /\ proc[Last] = "running"
       /\ proc' = [proc EXCEPT ![Last] = "gone"]
       /\ res' = IF res = "held" THEN "completed" ELSE res
       /\ UNCHANGED <<alive, holder, pc, seenDead, listed, seenStarted>>
(* A holder is alive while its process is: the starter, or process 1     *)
(* once it has stamped.                                                  *)
HolderAlive == IF holder = "F" THEN proc[1] = "running" ELSE alive
(* The releaser's reads: the holders, and the scan, which lists the pids *)
(* that exist and then reads each one's command line.                    *)
ReadHolders == /\ seenDead' = ~HolderAlive
               /\ UNCHANGED <<listed, seenStarted>>
List == /\ listed' = {i \in Procs : proc[i] \in {"forked", "running"}}
        /\ seenStarted' = FALSE /\ UNCHANGED seenDead
(* A scan sees K in a process whose command line carries it: process 1   *)
(* once exec'd, and process 2 from its fork on. Process 2's parent is    *)
(* process 1, whose argv carries --reservation-id K: a fork(2) child is  *)
(* a duplicate of its parent's memory, argv included, and a vfork(2)     *)
(* child runs in its parent's memory, until each execs (CPython v3.12.3  *)
(* Modules/_posixsubprocess.c:do_fork_exec uses vfork when it can).      *)
(* Process 1 forked is the starter's copy and carries no K. "forkUnseen" *)
(* sees only exec'd processes.                                           *)
CarriesK(i) == \/ proc[i] = "running"
               \/ i = 2 /\ proc[2] = "forked" /\ Variant # "forkUnseen"
ReadOne(i) == /\ seenStarted' = (seenStarted \/ (i \in listed /\ CarriesK(i)))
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
           /\ UNCHANGED <<alive, holder, proc, res>>
Release == /\ pc = Order[4] /\ pc' = "idle"
           /\ res' = IF res = "held" /\ seenDead /\ ~seenStarted
                     THEN "failed" ELSE res
           /\ UNCHANGED <<alive, holder, proc, seenDead, listed, seenStarted>>
Releaser == (\E n \in 1..4 : Step(n)) \/ Release
Next == Fork \/ (\E i \in {1, 2} : Exec(i)) \/ Stamp \/ Hand \/ HandEnd
        \/ Kill \/ Exit \/ Die \/ End \/ Releaser
(* The releaser runs on events; the model lets it run again and again.   *)
Spec == /\ Init /\ [][Next]_vars /\ WF_vars(Releaser)
TypeOK == /\ alive \in BOOLEAN /\ holder \in {"starter", "F"}
          /\ proc \in [{1, 2} -> {"none", "forked", "running", "gone"}]
          /\ res \in {"held", "completed", "failed"}
          /\ pc \in {"idle", "holders", "list", "read1", "read2"}
          /\ seenDead \in BOOLEAN /\ listed \subseteq {1, 2}
          /\ seenStarted \in BOOLEAN
(* A running job's reservation is never released: its slot and charge    *)
(* stay counted until it completes. The job is process Last: in a relay, *)
(* process 1 only stamps and hands on, and exits without launching when  *)
(* its stamp finds K released.                                           *)
RunningKept == Running => res # "failed"
(* The release still happens: the reservation of a holder that died      *)
(* with no job launched is released, so it holds no slot or charge for   *)
(* good.                                                                 *)
DeadReleased == (~alive /\ proc[1] = "none") ~> (res = "failed")
=======================================================================
