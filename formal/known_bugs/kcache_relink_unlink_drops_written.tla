\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE kcache_relink_unlink_drops_written ------------------
(***************************************************************************)
(* Not the code: the unlink of one of two names of a written file (two   *)
(* names a relink retried after EEXIST gave it) takes it out of written_, *)
(* as if its last link had gone.                                          *)
(*                                                                         *)
(* Put in by KeepsWritten <- FALSE. Expected: DcfsRecordsCurrent is       *)
(* violated: the O_TMPFILE file mapped, closed, linked (EEXIST), linked    *)
(* again under the other name, one name unlinked (no longer in written_), *)
(* a GETATTR's fill records its fields current, and a store through the   *)
(* mapping changes them unseen. MC_kcache_relink_retry.cfg, whose bounds  *)
(* this has, checks the rule that keeps it.                                *)
(***************************************************************************)
EXTENDS kcache

DropsWritten(o, n) == FALSE
=============================================================================
