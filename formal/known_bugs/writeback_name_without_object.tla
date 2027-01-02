\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE writeback_name_without_object --------------------
(***************************************************************************)
(* The code before row F4234: a directory's fsync, which makes a new       *)
(* object's name durable, is taken for that of the object, on a filesystem *)
(* that does not promise it (an ext4 without a journal).                   *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a create, and the directory's *)
(* fsync; a power loss would leave the name with nothing behind it. (Put   *)
(* in by NewGoesWithName <- On.)                                           *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
