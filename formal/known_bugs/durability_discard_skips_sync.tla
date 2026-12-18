\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE durability_discard_skips_sync -------------------
(***************************************************************************)
(* Not the code (review finding 1 on step 25.28d): the start after a      *)
(* poisoned run makes a fresh database but does not sync the backing       *)
(* before it caches, as the code then owed the sync only over an older     *)
(* cache whose last run was unclean. A phase 1 marks F dirty and its       *)
(* change sits in the backing's page cache; the run is poisoned and its    *)
(* cache, with the dirty mark, renamed aside; the fresh run may then cache *)
(* F's new state and make it durable while the backing's is not, and a     *)
(* power loss leaves the cache naming a state the backing lost.            *)
(*                                                                         *)
(* Re-introduced by BugDiscardSkipsSync. Expected: UnsyncedIsDirty is      *)
(* violated. TLC's shortest trace: the backing holds a change not yet      *)
(* durable at the first start, a commit's autocheckpoint fails before the  *)
(* owed sync, and the discard and restart leave the change undirtied (a    *)
(* phase 1's change, then the failure, is the same violation, longer).     *)
(***************************************************************************)
EXTENDS durability
=============================================================================
