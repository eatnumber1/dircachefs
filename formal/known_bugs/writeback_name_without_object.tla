\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE writeback_name_without_object --------------------
(***************************************************************************)
(* Not a promise any manual page makes, and dcfs's premise (BornWithName): *)
(* that a directory's fsync, which makes a new object's name durable,      *)
(* brings the object with it, no older than its create. Without it an      *)
(* fsync of the directory alone could not cover a new symlink, FIFO,       *)
(* socket or device node, which cannot be fsynced themselves, nor a new    *)
(* file before its own fsync.                                              *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a create, and the directory's *)
(* fsync; a power loss would leave the name with nothing behind it. (Put   *)
(* in by BornWithName <- NameAlone.)                                       *)
(***************************************************************************)
EXTENDS writeback

NameAlone == FALSE
=============================================================================
