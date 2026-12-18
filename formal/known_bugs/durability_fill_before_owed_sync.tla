\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE durability_fill_before_owed_sync ------------------
(***************************************************************************)
(* Not the code (the poison's review): a fresh database's start fills      *)
(* before it pays the sync it owes, as InitRoot filled the root before     *)
(* SyncIfOwed ran. The fill records what the backing holds in its page     *)
(* cache, which no dirty row covers, and may reach the cache's disk before *)
(* the backing's writeback; a power loss then leaves the cache naming a    *)
(* state the backing lost.                                                 *)
(*                                                                         *)
(* Re-introduced by BugFillBeforeOwedSync (Commit's gate on owedSync       *)
(* dropped). Expected: NoFillOfUnsynced is violated: the first start over  *)
(* a backing with a change not yet durable, and a fill.                    *)
(***************************************************************************)
EXTENDS durability
=============================================================================
