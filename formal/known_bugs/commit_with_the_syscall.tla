\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE commit_with_the_syscall ---------------------
(***************************************************************************)
(* Not the code: a create whose phase 1 and syscall are one step           *)
(* (C1From <- CommitWithTheSyscall). A phase 1 that fails, but reaches the *)
(* disk, comes with no syscall, and no state of such a model is that one   *)
(* (row F3273). Expected: CommitChangesNoBacking is violated.              *)
(***************************************************************************)
EXTENDS MC
CommitWithTheSyscall(p, r) ==
    /\ bCur.names[r.n] = NoObj
    /\ BeginMutation({r.n}, TRUE)
    /\ stamp' = stamp + 1
    /\ MutSyscall(p, [InFlight(r, "C_probe") EXCEPT !.eff = "ok"],
                  [bCur EXCEPT !.names = [@ EXCEPT ![r.n] = Obj(stamp)],
                               !.ver = stamp])
    /\ UNCHANGED servedWrong
=============================================================================
