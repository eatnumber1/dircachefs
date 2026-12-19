\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE durability_sync_before_expiry ---------------------
(***************************************************************************)
(* Known bug: the code before row F1062. The periodic sync point ran every *)
(* --sync_interval_sec (5 s by default), and its syncfs ran for any dirty  *)
(* row, however young: sooner than the kernel would write the row's state  *)
(* back by itself (vm.dirty_expire_centisecs, 30 s by default), against    *)
(* docs/rules/design/dirty-row-no-sooner.md.                               *)
(*                                                                         *)
(* Re-introduced by BugSyncBeforeExpiry. Expected: NoEarlySyncfs is        *)
(* violated: a dirty row (one recovery kept), a period's ticks, and a      *)
(* request whose sync point syncs the row before the expiry.               *)
(***************************************************************************)
EXTENDS durability
=============================================================================
