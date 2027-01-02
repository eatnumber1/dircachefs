\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE reval_exec_limits --------------------------
(***************************************************************************)
(* What an exec through dcfs (reval_exec.tla) does not have:               *)
(*                                                                         *)
(*  - reval_exec_release_overtaken: what the order of the RELEASEs buys.   *)
(*    One thread reads them as the kernel queued them, and with            *)
(*    passthrough none is held back until max_background wait. With        *)
(*    several threads, or the io_uring ring, an exec's OPEN can be handled *)
(*    before the RELEASE of an earlier close(2). dcfs counts the writer    *)
(*    until then: an exec after the close is refused                       *)
(*    (NoRefusalWithoutAWriter). Whoever brings either has to make this    *)
(*    configuration pass without a violation.                              *)
(*  - reval_exec_passthrough_lost: the exception of NoStartBesideAWriter.  *)
(*    dcfs cannot tell the mapping from its own write fd there             *)
(*    (NoStartWithoutException).                                           *)
(*  - reval_exec_late_writer: dcfs handles a writer's OPEN after its       *)
(*    answer to an exec, and the mmap and the close come before the        *)
(*    kernel's look at the FUSE inode. The program starts, and the other   *)
(*    may write it (NobodyWritesWhatRuns), where natively its open would   *)
(*    have failed or the exec. Only the kernel can look later.             *)
(***************************************************************************)
EXTENDS MCreval_exec
=============================================================================
