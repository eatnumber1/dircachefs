\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE phase3_f_attrs_seq_only ----------------------
(***************************************************************************)
(* Not historical (row F1513): the phase-3 guard of F with only its        *)
(* `fm.seq = fsnap` half. Put in by overriding FAttrsOwned with            *)
(* FAttrsSeqOnly.                                                          *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: one setattr of F runs phase 1;   *)
(* a second runs phase 1 after it (its fsnap is the latest), its syscall   *)
(* and its statx; the first one's syscall changes F; the second records    *)
(* what it read, behind F now.                                             *)
(***************************************************************************)
EXTENDS MC
FAttrsSeqOnly(r) == fm.seq = r.fsnap
=============================================================================
