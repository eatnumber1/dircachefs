\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE instance_dead_mount_removes_files ------------------
(***************************************************************************)
(* Known bug: an earlier version of the code. A daemon whose session ended *)
(* with its mount still there (a signal, a refused FUSE_INIT: dcfs never   *)
(* unmounts itself) removed its files before it let go of its instance     *)
(* lock. The administrator's umount of the dead mount in between found no  *)
(* lock file and returned while the daemon still held the database, which  *)
(* the next start then refused. Expected, every exit orderly:              *)
(* OwnerReleased is violated: A's session ends; A removes its lock file;   *)
(* the helper finds none, unmounts and returns; A still holds the instance *)
(* lock.                                                                   *)
(***************************************************************************)
EXTENDS instance
=============================================================================
