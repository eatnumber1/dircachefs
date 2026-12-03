\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE sync_straddles_attach ------------------------
(***************************************************************************)
(* Not the code, and not historical (step 25.28f): arm C's sync point      *)
(* takes its snapshot of D's guard when BTRFS_IOC_WAIT_SYNC returns, not   *)
(* at BeginSync before the attach (SyncClearsD <- ClearsIfNoneInFlight: no *)
(* mutation of D in flight at the clear, whatever ran since). A mutation   *)
(* whose phase 1 ran before the attach and whose syscall ran after it      *)
(* (fs/btrfs/transaction.c:880 (Linux v6.18,                               *)
(* `btrfs_attach_transaction_barrier`)) is in transaction T + 1, which the *)
(* wait does not wait for.                                                 *)
(*                                                                         *)
(* Expected: CrashSafe is violated: a create of a in D (phase 1: D dirty), *)
(* the sync point (BeginSync and the commit of T), the create's syscall    *)
(* (in T + 1), its phase 3 and End (a recorded present, nothing in         *)
(* flight), ClearDirty takes D out; a power loss keeps that database and   *)
(* loses the create: a would be served present. The fixed model holds in   *)
(* these bounds: MC_sync_btrfs_c_setattr has them (and more).              *)
(***************************************************************************)
EXTENDS MC

ClearsIfNoneInFlight(r) == inflight = 0
=============================================================================
