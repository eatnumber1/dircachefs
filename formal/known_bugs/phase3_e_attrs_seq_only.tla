\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE phase3_e_attrs_seq_only ----------------------
(***************************************************************************)
(* Not historical (row F1513): a rename's phase-3 guard of E with only its *)
(* `ge.seq = emseq` half. Put in by overriding RenameEAttrsOwned with      *)
(* EAttrsSeqOnly.                                                          *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: a rename of E within its parent  *)
(* runs phase 1; a rename of a in D to c in E runs phase 1 after it (its   *)
(* emseq is the latest), its syscall and its statx of E; the first         *)
(* rename's syscall changes E; the second records what it read.            *)
(***************************************************************************)
EXTENDS MC
EAttrsSeqOnly(r) == ge.seq = r.emseq
=============================================================================
