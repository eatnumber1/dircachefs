\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE lifetime_writable_open_unclean -------------------
(***************************************************************************)
(* The code before F1555: DESTROY with a file still open for writing       *)
(* (SIGTERM, or a lazy unmount: libfuse aborts the connection) skipped it, *)
(* so it stayed in open_for_write_, FinishRun's sync point kept its row    *)
(* dirty, and the clean-shutdown flag stayed unset: the next start         *)
(* recovered a run that had not crashed. The fix: Destroy ends its writes  *)
(* (EndWriting), its attributes left unknown, so the sync point clears it. *)
(*                                                                         *)
(* Put in by BugWritableOpenUnclean, with DestroyWithOpens. Expected:      *)
(* DestroyRecordsClean is violated: TMPFILE (open for writing); DESTROY.  *)
(***************************************************************************)
EXTENDS MClifetime
=============================================================================
