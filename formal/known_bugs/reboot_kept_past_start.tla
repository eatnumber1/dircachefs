\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE reboot_kept_past_start ----------------------
(***************************************************************************)
(* Not the code: the start keeps the boot mark (fm.reboot) after its       *)
(* first run's start, so a later daemon crash looks like a reboot          *)
(* (StartRun without its `reboot` clear).                                  *)
(*                                                                         *)
(* Put in by StartRun <- StartRunKeepsReboot. Expected: CrashSafe is       *)
(* violated: a power loss, the start, F opened, a read stamps its access   *)
(* time in memory, the daemon dies, its holder closes, and the restart's   *)
(* late close, reading the stale mark, records the unwritten access time   *)
(* clean.                                                                  *)
(***************************************************************************)
EXTENDS MC

StartRunKeepsReboot ==
    /\ mode = "start"
    /\ Commit([dbCur EXCEPT !.clean = FALSE], TRUE)
    /\ mode' = "probe"
    /\ UNCHANGED <<fm, bCur, bSeq, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>
=============================================================================
