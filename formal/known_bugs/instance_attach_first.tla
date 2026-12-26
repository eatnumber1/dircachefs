\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE instance_attach_first ------------------------
(***************************************************************************)
(* Known bug: the code before row F1453: the mount is attached as it is    *)
(* made, so a start that fails after that (the lock file's rename, the     *)
(* cache's record of the connection, a refused FUSE_INIT) leaves a dead    *)
(* mount while mount(8) reports the failure. BugAttachFirst puts it back,  *)
(* with A starting. Expected: FailedLeavesNothing is violated: A mounts,   *)
(* fails before its lock file is in place, and mount(8) says so with the   *)
(* mount there.                                                            *)
(***************************************************************************)
EXTENDS instance
=============================================================================
