\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE phase3_attrs_seq_only -----------------------
(***************************************************************************)
(* Not historical (row F1513): the phase-3 guard of D with only its        *)
(* `seq = mseq` half: no guard event of D since phase 1, but not that this *)
(* mutation is the only one in flight (Owns: `inflight = 1`). Put in by    *)
(* overriding DirAttrsOwned with DirAttrsSeqOnly.                          *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: a drename runs phase 1; a create *)
(* runs phase 1 after it (its mseq is the latest seq), its syscall, its    *)
(* probe and its statx of D; the drename's syscall changes D; the create   *)
(* records the attributes it read, which seq alone does not refuse.       *)
(***************************************************************************)
EXTENDS MC
DirAttrsSeqOnly(r) == seq = r.mseq
=============================================================================
