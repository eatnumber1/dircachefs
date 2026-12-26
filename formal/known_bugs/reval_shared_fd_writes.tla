\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE reval_shared_fd_writes -----------------------
(***************************************************************************)
(* Known bug: row F3096. dcfs opened the shared backing fd O_RDWR for      *)
(* every open, a reader's too, so while any program had the file open      *)
(* through dcfs an exec of it from the backing failed with ETXTBSY.        *)
(* Fixed: the shared fd is O_RDONLY.                                       *)
(*                                                                         *)
(* Re-introduced by BugSharedFdWrites. Expected:                           *)
(* ExecRefusedOnlyWhileWritten is violated: one open O_RDONLY.             *)
(***************************************************************************)
EXTENDS MCreval
=============================================================================
