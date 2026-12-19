\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE kcache_drop_before_change ----------------------
(***************************************************************************)
(* Not the proposed code: "drop_at_open"'s notify_inval_inode sent before *)
(* the open's change of dcfs's state (BeginWriting), with a GETATTR       *)
(* answered between, which only a dcfs serving more than one request at a *)
(* time could do (row F1552). The GETATTR is answered as for a file not   *)
(* open for writing, with the full timeout, and installed after the drop: *)
(* the fix is undone.                                                     *)
(*                                                                         *)
(* Put in by BugDropBeforeChange, with Fixes = {"drop_at_open"}.          *)
(* Expected: KernelServesCurrent is violated: lookup, create, the early   *)
(* drop, GETATTR (kept), the writable open, mmap, a store.                *)
(***************************************************************************)
EXTENDS kcache
=============================================================================
