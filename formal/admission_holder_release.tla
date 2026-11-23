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
(* runs the starter's program).                                          *)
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
(* Variant "holdersFirst" is the design. "scanFirst" reads the running   *)
(* jobs first: a launch and the starter's exit between the two reads     *)
(* fail the reservation of a running job, whose charge is then lost.     *)
(* "exitBeforeExec" reads the holders first but lets the starter exit    *)
(* between fork and exec: the holder is read dead, the scan misses the   *)
(* job not yet exec'd, and the job then runs with its reservation        *)
(* failed. One reservation K and one releaser are enough for both.       *)
EXTENDS Naturals
CONSTANTS Variant
VARIABLES alive, job, res, pc, seenDead, seenStarted
vars == <<alive, job, res, pc, seenDead, seenStarted>>
ASSUME Variant \in {"holdersFirst", "scanFirst", "exitBeforeExec"}
(* alive: the holder process. job: K's job, "none", "forked" (a child    *)
(* that has not exec'd foreman.py yet), "running" or "ended". res: K in  *)
(* the ledger, "held", "completed" (its job ended and reported) or       *)
(* "failed" (released). pc: the releaser's place; seenDead and           *)
(* seenStarted what it has read so far.                                  *)
Init == /\ alive = TRUE /\ job = "none" /\ res = "held"
        /\ pc = "idle" /\ seenDead = FALSE /\ seenStarted = FALSE
(* The starter launches the job it reserved in two steps: Fork, then the *)
(* child's Exec, after which the child is a foreman.py process whose     *)
(* argv carries --reservation-id K, as                                   *)
(* tools/agents/admission.py:running_models reads it: the first step at  *)
(* which the scan can see K. The starter does not read the ledger again  *)
(* first: its reservation is its own.                                    *)
Fork == /\ alive /\ job = "none" /\ job' = "forked"
        /\ UNCHANGED <<alive, res, pc, seenDead, seenStarted>>
Exec == /\ job = "forked" /\ job' = "running"
        /\ UNCHANGED <<alive, res, pc, seenDead, seenStarted>>
(* The starter exits, after its launch or without one. The design's      *)
(* obligation: not between Fork and Exec ("exitBeforeExec" breaks it).   *)
Exit == /\ alive /\ (job # "forked" \/ Variant = "exitBeforeExec")
        /\ alive' = FALSE
        /\ UNCHANGED <<job, res, pc, seenDead, seenStarted>>
(* The job ends and completes K (reservation-complete). A reservation    *)
(* already failed is not found: its charge is lost.                      *)
End == /\ job = "running" /\ job' = "ended"
       /\ res' = IF res = "held" THEN "completed" ELSE res
       /\ UNCHANGED <<alive, pc, seenDead, seenStarted>>
ReadHolders == seenDead' = ~alive
ReadStarted == seenStarted' = (job = "running")
(* The releaser's two reads, in the variant's order, then the release.   *)
First == /\ pc = "idle" /\ pc' = "read"
         /\ IF Variant = "scanFirst"
            THEN ReadStarted /\ UNCHANGED seenDead
            ELSE ReadHolders /\ UNCHANGED seenStarted
         /\ UNCHANGED <<alive, job, res>>
Second == /\ pc = "read" /\ pc' = "decide"
          /\ IF Variant = "scanFirst"
             THEN ReadHolders /\ UNCHANGED seenStarted
             ELSE ReadStarted /\ UNCHANGED seenDead
          /\ UNCHANGED <<alive, job, res>>
Release == /\ pc = "decide" /\ pc' = "idle"
           /\ res' = IF res = "held" /\ seenDead /\ ~seenStarted
                     THEN "failed" ELSE res
           /\ UNCHANGED <<alive, job, seenDead, seenStarted>>
Next == Fork \/ Exec \/ Exit \/ End \/ First \/ Second \/ Release
(* The releaser runs on events; the model lets it run again and again.   *)
Spec == /\ Init /\ [][Next]_vars
        /\ WF_vars(First) /\ WF_vars(Second) /\ WF_vars(Release)
TypeOK == /\ alive \in BOOLEAN
          /\ job \in {"none", "forked", "running", "ended"}
          /\ res \in {"held", "completed", "failed"}
          /\ pc \in {"idle", "read", "decide"}
          /\ seenDead \in BOOLEAN /\ seenStarted \in BOOLEAN
(* A running job's reservation is never released: its slot and charge    *)
(* stay counted until it completes.                                      *)
RunningKept == job = "running" => res # "failed"
(* The release still happens: the reservation of a holder that died      *)
(* with no job launched is released, so it holds no slot or charge for   *)
(* good.                                                                 *)
DeadReleased == (~alive /\ job = "none") ~> (res = "failed")
=======================================================================
