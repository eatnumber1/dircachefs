\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE instance_prepare_after_mount --------------------
(***************************************************************************)
(* Known bug: the code before "Option 1" (russ, 2026-12-11): the daemon's  *)
(* files are made after the mount, so a start that fails there (a read-    *)
(* only or full /run) leaves a dead mount while mount(8) reports the       *)
(* failure, and systemd counts the unit mounted. BugPrepareAfterMount puts *)
(* it back, with A starting. Expected: FailedLeavesNothing is violated: A  *)
(* takes its instance lock, mounts, and its preparation fails with the     *)
(* mount there.                                                            *)
(***************************************************************************)
EXTENDS instance
=============================================================================
