\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE dead_conn_fresh_db -------------------------
(***************************************************************************)
(* What the start does not deliver yet (row F1607): a start with a fresh   *)
(* cache database (no held_inodes row, no dirty row: nothing says what     *)
(* was open) while a dead connection of the cache lives. Where the cache's *)
(* disk had failed, the start refuses (dcfs/cache_failure.h). The          *)
(* code's rule is to serve every inode uncached until the connection       *)
(* goes; the model does not have it. Put in by Recover <- RecoverFresh:    *)
(* the start begins from an empty database. Expected: DeadConnUnknown is   *)
(* violated: a writable open of F, the daemon dies, the start from a       *)
(* fresh database, a getattr records F's attributes current while the      *)
(* dead mount may still write F.                                           *)
(***************************************************************************)
EXTENDS MC

RecoverFresh ==
    /\ mode = "recover"
    /\ CommitAfter({dbCur}, NewDB(bCur), TRUE)
    /\ mode' = "start"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>
=============================================================================
