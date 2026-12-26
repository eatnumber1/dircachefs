\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE reval_write_fd_beside_passthrough -----------------
(***************************************************************************)
(* A bug the code does not have: a write fd kept with passthrough too,     *)
(* until the last writable RELEASE. The kernel sends that after close(2)   *)
(* has returned, so a program written through dcfs and run at once from    *)
(* the backing could fail with ETXTBSY. With passthrough dcfs opens a      *)
(* descriptor for each write it makes itself instead.                      *)
(*                                                                         *)
(* Put in by BugWriteFdBesidePassthrough. Expected:                        *)
(* WriteFdOnlyBesideWriters is violated: one open O_WRONLY.                *)
(***************************************************************************)
EXTENDS MCreval
=============================================================================
