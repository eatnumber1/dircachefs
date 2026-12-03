\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE spinup_readdir_repopulates ---------------------
(***************************************************************************)
(* Not the code (step 25.28g): a readdir that populates D even when its    *)
(* listing is complete (DirCacheFS::ListCached without IsDirComplete).     *)
(*                                                                         *)
(* Put in by RDFrom <- RDFromAlwaysPopulates, in MC_spinup_dir.cfg's      *)
(* configuration. Expected: DirSpinOnce is violated: the first listing    *)
(* spins the disk up; the disk idles and the kernel drops its caches; the *)
(* next readdir reads D's blocks again and spins it up a second time.     *)
(***************************************************************************)
EXTENDS spinup

RDFromAlwaysPopulates(p, r) ==
    IF r.attempts = 0
    THEN /\ NoServe
         /\ Syscall(p, [r EXCEPT !.pc = "PD_read", !.attempts = 1])
         /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
         /\ UNCHANGED stamp
    ELSE RDFromCode(p, r)
=============================================================================
