\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE sync_written_bit_slow_path ---------------------
(***************************************************************************)
(* Not the code, and not historical (step 25.28f): BeginWriting sets F's   *)
(* row's written bit only on its slow path, when it commits kSync          *)
(* (FSetMarksWritten <- MarksWrittenSlowOnly), under btrfs, arm C, no      *)
(* flushoncommit, each fset a write or a setattr. Once F is durably dirty  *)
(* the fast path commits nothing new of the row's reason, so a write after *)
(* a setattr leaves the bit clear.                                         *)
(*                                                                         *)
(* Expected: CrashSafe is violated: F's setattr (the slow path: its row    *)
(* "mut", not written), F's write (the fast path: the bit stays clear),    *)
(* the sync point: the commit, taken to cover a row with no write in it,   *)
(* persists no part of F (the write is not written back), ClearDirty takes *)
(* F's row out with F's new attributes; a power loss keeps that database   *)
(* and loses F's write (FileOK). The fixed model holds in these bounds:    *)
(* MC_sync_btrfs_c_keep_mixed has them (and more).                         *)
(***************************************************************************)
EXTENDS MC

MarksWrittenSlowOnly(w, sync) == w /\ sync
=============================================================================
