\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE nfs_sync ------------------------------
(***************************************************************************)
(* What dcfs may conclude from the sync calls it makes on an NFS mount     *)
(* (rows F1628, F3118; README.md, "Sync calls on an NFS mount").           *)
(*                                                                         *)
(* One change of a file, made before the calls, whoever made it. An NFS    *)
(* client sends a page to the server (WRITE), which may answer with the    *)
(* data in its memory alone, and later asks it to make it durable          *)
(* (COMMIT). `c`, how far the change has got:                              *)
(*   "dirty"       in the client's memory;                                 *)
(*   "writing"     its WRITE is under way, its page under writeback;       *)
(*   "unstable"    the WRITE is answered, no COMMIT sent;                  *)
(*   "committing"  its COMMIT is under way;                                *)
(*   "durable"     the COMMIT succeeded;                                   *)
(*   "failed"      the server refused the WRITE or the COMMIT: the client  *)
(*                 drops the change, which may be gone with the server's   *)
(*                 memory.                                                 *)
(*                                                                         *)
(* The client (Linux v6.12, v6.18, v7.3). Its writeback sends a WRITE, and *)
(* a COMMIT after the last of them, for which nobody waits                 *)
(* (fs/nfs/write.c:nfs_writepages, nfs_io_completion_commit). `listed`:    *)
(* the inode is on the superblock's list of dirty ones. Sending the page   *)
(* takes it off, the WRITE's answer puts it on again                       *)
(* (nfs_mark_request_commit), and it stays there while a COMMIT is under   *)
(* way (nfs_write_inode, out_mark_dirty). A failure is kept for the file's *)
(* descriptors (`fileErr`) and for the superblock's (`sbErr`), each told   *)
(* once here; the first goes with the inode, once nothing of it is under   *)
(* way and no fsync has it open (Evict; kernel_facts_nfs_test,             *)
(* AnEvictedInodeTakesItsCommitErrorWithIt).                               *)
(*                                                                         *)
(* syncfs (fs/sync.c:sync_filesystem, fs/fs-writeback.c:sync_inodes_sb):   *)
(*   pass 1  writes every listed inode, and waits for nothing;             *)
(*   pass 2  writes every listed inode, and waits for its COMMITs under    *)
(*           way (nfs_write_inode with WB_SYNC_ALL), not for its WRITEs    *)
(*           (__writeback_single_inode, wbc->for_sync);                    *)
(*   wait    waits for the pages under writeback, not for a COMMIT.        *)
(* So one whose pass 2 passes the inode with its WRITE under way returns 0 *)
(* with the COMMIT under way or not yet sent.                              *)
(* fsync, by a new descriptor: waits for all of it.                        *)
(*                                                                         *)
(* dcfs makes `Calls`, one after the other, and concludes that the change  *)
(* is durable if all returned 0:                                           *)
(*   Start  wherever a syncfs has to prove something: a fresh start, a new *)
(*          mountpoint, DCFS_IOC_SYNC and the read-only remount that asks  *)
(*          for it: two syncfs (backing.cc, SyncEveryBacking);             *)
(*   Point  what a sync point makes (row F3118; sync_point.cc, kSyncfs): the*)
(*          fsync of each file, then a syncfs by the descriptor of the     *)
(*          mount that dcfs has held since before the change. (The fsync   *)
(*          alone: known_bugs/nfs_sync_fsync_alone.)                       *)
(*                                                                         *)
(* Left out: what a call hears after one that failed (dcfs then does not   *)
(* conclude: the start fails, a point marks its rows); an error that       *)
(* somebody was told of before dcfs opened its descriptor, which natively  *)
(* no call tells again; and a later change of the same page, between the   *)
(* answer of the WRITE and the COMMIT: the client then writes the page anew*)
(* (fs/nfs/write.c:nfs_lock_and_join_requests takes it off the list of what*)
(* to commit), so each call, an fsync too, may return 0 with that under    *)
(* way. dcfs has a row for the later change (README.md).                   *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS
    Calls,       \* the calls, in order: "syncfs", "fsync"
    \* The server may restart between a WRITE and its COMMIT: the COMMIT's
    \* other verifier has the client write the page again.
    Restarts

Start == <<"syncfs", "syncfs">>
Point == <<"fsync", "syncfs">>
OneSyncfs == <<"syncfs">>
FsyncAlone == <<"fsync">>

ASSUME /\ Restarts \in BOOLEAN
       /\ \A i \in 1..Len(Calls) : Calls[i] \in {"syncfs", "fsync"}

VARIABLES
    c,        \* how far the change has got
    listed,   \* the inode is on the superblock's dirty list
    fileErr,  \* an error that a descriptor of the file is still told of
    sbErr,    \* an error that dcfs's descriptor of the mount is
    call,     \* which of Calls is next, or under way
    at,       \* where in it: "begin", "pass1", "pass2", "wait", "fsync", or
              \* "end": every call has returned 0 ("concluded"), or one an
              \* error ("told")
    result

vars == <<c, listed, fileErr, sbErr, call, at, result>>

TypeOK ==
    /\ c \in {"dirty", "writing", "unstable", "committing", "durable",
              "failed"}
    /\ listed \in BOOLEAN /\ fileErr \in BOOLEAN /\ sbErr \in BOOLEAN
    /\ call \in 1..Len(Calls) + 1
    /\ at \in {"begin", "pass1", "pass2", "wait", "fsync", "end"}
    /\ result \in {"none", "concluded", "told"}
    /\ (at = "end") = (result # "none")

Settled == c \in {"durable", "failed"}

-----------------------------------------------------------------------------
(* The client's own writeback and the server, at any moment.               *)

Daemon == <<call, at, result>>

SendWrite ==
    /\ c = "dirty" /\ c' = "writing" /\ listed' = FALSE
    /\ UNCHANGED <<fileErr, sbErr, Daemon>>
SendCommit ==
    /\ c = "unstable" /\ c' = "committing"
    /\ UNCHANGED <<listed, fileErr, sbErr, Daemon>>
WriteAnswered ==
    /\ c = "writing" /\ c' = "unstable" /\ listed' = TRUE
    /\ UNCHANGED <<fileErr, sbErr, Daemon>>
CommitAnswered ==
    /\ c = "committing" /\ c' = "durable"
    /\ UNCHANGED <<listed, fileErr, sbErr, Daemon>>
Refused ==
    /\ c \in {"writing", "committing"} /\ c' = "failed"
    /\ fileErr' = TRUE /\ sbErr' = TRUE
    /\ UNCHANGED <<listed, Daemon>>
ServerRestarted ==
    /\ Restarts /\ c = "committing" /\ c' = "dirty" /\ listed' = TRUE
    /\ UNCHANGED <<fileErr, sbErr, Daemon>>
Unlist ==
    /\ Settled /\ listed /\ listed' = FALSE
    /\ UNCHANGED <<c, fileErr, sbErr, Daemon>>
Evict ==
    /\ Settled /\ ~listed /\ at # "fsync" /\ fileErr /\ fileErr' = FALSE
    /\ UNCHANGED <<c, listed, sbErr, Daemon>>

-----------------------------------------------------------------------------
(* dcfs's calls.                                                           *)

Client == <<c, listed, fileErr, sbErr>>

Begin ==
    /\ at = "begin"
    /\ IF call > Len(Calls)
       THEN at' = "end" /\ result' = "concluded"
       ELSE /\ at' = IF Calls[call] = "syncfs" THEN "pass1" ELSE "fsync"
            /\ UNCHANGED result
    /\ UNCHANGED <<Client, call>>

\* The call returns, with an error or 0.
Returns(error) ==
    IF error
    THEN at' = "end" /\ result' = "told" /\ UNCHANGED call
    ELSE at' = "begin" /\ call' = call + 1 /\ UNCHANGED result

Pass1 ==
    /\ at = "pass1" /\ at' = "pass2"
    /\ c' = IF ~listed THEN c
            ELSE CASE c = "dirty" -> "writing" [] c = "unstable" -> "committing"
                   [] OTHER -> c
    /\ listed' = (listed /\ c \in {"unstable", "committing"})
    /\ UNCHANGED <<fileErr, sbErr, call, result>>

\* The inode is not listed, or has no more to send and no COMMIT under way: on
\* to the wait.
Pass2Ends ==
    /\ at = "pass2" /\ (listed => Settled \/ c = "writing") /\ at' = "wait"
    /\ listed' = FALSE
    /\ UNCHANGED <<c, fileErr, sbErr, call, result>>
\* What a waiting call sends itself: pass 2 for a listed inode, or an fsync.
Sends ==
    /\ (at = "pass2" /\ listed) \/ at = "fsync"
    /\ \/ c = "dirty" /\ c' = "writing"
       \/ c = "unstable" /\ c' = "committing"
    /\ UNCHANGED <<listed, fileErr, sbErr, Daemon>>
Waited ==
    /\ at = "wait" /\ c # "writing"
    /\ Returns(sbErr) /\ sbErr' = FALSE
    /\ UNCHANGED <<c, listed, fileErr>>
Fsynced ==
    /\ at = "fsync" /\ Settled
    /\ Returns(fileErr) /\ fileErr' = FALSE
    /\ UNCHANGED <<c, listed, sbErr>>

Ended == at = "end" /\ UNCHANGED vars

\* The change as the calls may find it. (Failed, and nobody told yet.)
Init ==
    /\ c \in {"dirty", "writing", "unstable", "committing", "durable",
              "failed"}
    /\ listed = (c \in {"dirty", "unstable", "committing"})
    /\ sbErr = (c = "failed") /\ fileErr = sbErr
    /\ call = 1 /\ at = "begin" /\ result = "none"

Next ==
    \/ SendWrite \/ SendCommit \/ WriteAnswered \/ CommitAnswered \/ Refused
    \/ ServerRestarted \/ Unlist \/ Evict
    \/ Begin \/ Pass1 \/ Pass2Ends \/ Sends \/ Waited \/ Fsynced \/ Ended

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
\* dcfs concludes only what is so.
DurableIfConcluded == result = "concluded" => c = "durable"
=============================================================================
