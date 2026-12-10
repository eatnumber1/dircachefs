\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE ident_stub_time_epoch -----------------------
(***************************************************************************)
(* The code before 78e79a6e0: a boundary root's statx whose times are no   *)
(* time rewrote an existing stub's times to the epoch, so a stub that had  *)
(* held its boundary's times went back to the epoch.                       *)
(*                                                                         *)
(* Put in by BugStubTimeEpoch <- MCTrue, on MC_ident_stubs_bad_time.cfg.   *)
(* Expected: Invariant StubTimesNotOverwritten is violated.                *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
