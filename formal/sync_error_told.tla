\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE sync_error_told --------------------------
(***************************************************************************)
(* Who is told that a change could not be written, once two requests that  *)
(* ask the kernel for that overlap (row F4257). README.md, "Application    *)
(* sync calls".                                                            *)
(*                                                                         *)
(* One object, a directory or a file (Shared), with one change, which the  *)
(* kernel tries to write once, at any time or in an fsync. Requests ask    *)
(* for the error:                                                          *)
(* - a program's FSYNCDIR or FSYNC (Fsyncdir, SyncOpenFile);               *)
(* - a sync point (SyncPoint::Try);                                        *)
(* - of a file, the RELEASE of its last writer (UnheardWriteError), while  *)
(*   others have it open still.                                            *)
(* Each hears the answer and, if that is an error, notes it for every open *)
(* in the same step (NoteWriteError, in memory). A program is told the     *)
(* error by its own fsync, or by the note (TellWriteError). Then the       *)
(* object's dirty row gets it, which waits for the database (MarkFailed).  *)
(* That one is for a later start, and for a sync point: one that hears 0   *)
(* deletes the row, unless the row says that the object has failed         *)
(* (ClearSynced).                                                          *)
(*                                                                         *)
(* The kernel tells an error once to each open file that was there when it *)
(* came, and to the first one opened later if nobody had asked             *)
(* (errseq_sample, errseq_check_and_advance: lib/errseq.c, Linux v6.18). A *)
(* sync point, and an FSYNCDIR, open a file for the call. All opens of a   *)
(* file share one open file of dcfs's (BackingFile::fd), which is made     *)
(* when the first program opens it (MakeBackingFile): before the error or  *)
(* after. So any of them may hear 0 because another was told. Only the     *)
(* note can tell the program then, and dcfs may hear the 0 before the      *)
(* error that the kernel gave first: io_uring promises no order of         *)
(* completions, and threads have none.                                     *)
(*                                                                         *)
(* A premise, the kernel's: the FSYNCs of a file, or the FSYNCDIRs of a    *)
(* directory, come one at a time through a mount (fuse_fsync and           *)
(* fuse_dir_fsync hold the inode's i_rwsem: fs/fuse/file.c, dir.c, Linux   *)
(* v6.12, v6.18, v7.3-rc7). A RELEASE and a sync point hold no such lock.  *)
(*                                                                         *)
(* The rule (Order). What asks for the error of one object has an order:   *)
(* one at a time, from before the open of the file that it asks (or the    *)
(* call on the shared one) until the error is in the row. Its holder waits *)
(* for the source's disk, and then for the database's write lock. A        *)
(* program's open does not ask, and does not wait for it.                  *)
(*                                                                         *)
(* Left out: a directory where the fsync fails again each time             *)
(* (FsyncTellsOnce); what a start does with the rows (writeback.tla); a    *)
(* row that the database refuses (RecordFailures); programs that open the  *)
(* object after another was told; and a FLUSH on NFS, which looks at the   *)
(* note too (UntoldWriteError) and so has to have the order as well.       *)
(***************************************************************************)

CONSTANTS
    Programs,
    Shared,     \* the object is a file, whose opens share an open file
    Others,     \* what asks beside the programs: "point", "release"
    Order       \* "to_row", the rule; "to_note", until the error is noted in
                \* memory; "none", the code of today, were two to overlap
ASSUME /\ Shared \in BOOLEAN /\ Order \in {"to_row", "to_note", "none"}
       /\ Others \subseteq {"point", "release"}
       /\ "release" \in Others => Shared

Procs == Programs \cup Others
\* The open file that a request asks: its own, or the one of all opens.
FileOf(p) == IF Shared /\ p # "point" THEN "shared" ELSE p
OpenFiles == {FileOf(p) : p \in Procs}

VARIABLES
    change,  \* "pending", "written" (on the disk) or "lost"
    err,     \* the kernel's error: "none", "unseen", or "seen" by a request
    open,    \* the programs (and the last writer) have the object open
    pc,      \* each request: "idle"; "asks": it has its open file; "done":
             \* the kernel has answered; "noted": the row is to get the error
    owed,    \* the open files that the kernel tells the error
    bad,     \* the requests that the kernel has told an error
    noted,   \* the error is noted for the opens
    row,     \* the object's dirty row: "dirty", "failed" or "none"
    told,    \* the programs that were told
    lied     \* ghost: a program was told that its change is on the disk
vars == <<change, err, open, pc, owed, bad, noted, row, told, lied>>

TypeOK ==
    /\ change \in {"pending", "written", "lost"}
    /\ err \in {"none", "unseen", "seen"}
    /\ pc \in [Procs -> {"idle", "asks", "done", "noted"}]
    /\ row \in {"dirty", "failed", "none"}
    /\ owed \subseteq OpenFiles /\ bad \subseteq Procs
    /\ told \subseteq Programs /\ {open, noted, lied} \subseteq BOOLEAN

Init ==
    /\ change = "pending" /\ err = "none" /\ open = FALSE
    /\ pc = [p \in Procs |-> "idle"]
    /\ owed = {} /\ bad = {} /\ noted = FALSE /\ row = "dirty"
    /\ told = {} /\ lied = FALSE

To(p, s) == pc' = [pc EXCEPT ![p] = s]

\* An open file made now is told an error that nobody has asked for.
Opened(f) == IF err = "unseen" THEN owed \cup {f} ELSE owed \ {f}

\* The kernel writes the change, in an fsync or on its own.
Writeback ==
    /\ change = "pending"
    /\ \/ change' = "written" /\ UNCHANGED <<err, owed>>
       \/ /\ change' = "lost" /\ err' = "unseen"
          /\ owed' = {f \in OpenFiles :
                        \/ f = "shared" /\ open
                        \/ \E p \in Procs :
                             f = p /\ FileOf(p) = p /\ pc[p] = "asks"}
    /\ UNCHANGED <<open, pc, bad, noted, row, told, lied>>

\* The programs open the object, which nobody had open: the error may have
\* come since the change was made, and a sync point may have been told it.
Open ==
    /\ ~open /\ open' = TRUE
    /\ owed' = IF Shared THEN Opened("shared") ELSE owed
    /\ UNCHANGED <<change, err, pc, bad, noted, row, told, lied>>

Begin(p) ==
    /\ pc[p] = "idle" /\ To(p, "asks")
    /\ p # "point" => open
    /\ CASE Order = "to_row" -> \A q \in Procs : pc[q] = "idle"
         [] Order = "to_note" -> \A q \in Procs : pc[q] \in {"idle", "noted"}
         [] Order = "none" -> TRUE
    /\ p \in Programs => \A q \in Programs : pc[q] = "idle"  \* the premise
    /\ owed' = IF FileOf(p) = "shared" THEN owed ELSE Opened(p)
    /\ UNCHANGED <<change, err, open, bad, noted, row, told, lied>>

\* The kernel answers, once there is nothing left to write. (A RELEASE writes
\* nothing and may ask before that: it hears 0 then, and owes nobody.)
Answer(p) ==
    /\ pc[p] = "asks" /\ (change # "pending" \/ p = "release")
    /\ To(p, "done")
    /\ bad' = IF FileOf(p) \in owed THEN bad \cup {p} ELSE bad \ {p}
    /\ err' = IF FileOf(p) \in owed THEN "seen" ELSE err
    /\ owed' = owed \ {FileOf(p)}
    /\ UNCHANGED <<change, open, noted, row, told, lied>>

\* dcfs hears the answer, and not always in the order in which the kernel gave
\* two. It notes an error for the opens. A program is told that, or else what
\* was noted before, if its open was not told that. A sync point that hears 0
\* deletes the row.
Hear(p) ==
    /\ pc[p] = "done" /\ To(p, IF p \in bad THEN "noted" ELSE "idle")
    /\ row' = IF p = "point" /\ p \notin bad /\ row = "dirty"
              THEN "none" ELSE row
    /\ noted' = (noted \/ p \in bad)
    /\ told' = IF noted' THEN told \cup ({p} \cap Programs) ELSE told
    /\ lied' = (lied \/ (/\ p \in Programs /\ p \notin told'
                         /\ change = "lost"))
    /\ UNCHANGED <<change, err, open, owed, bad>>

Record(p) ==
    /\ pc[p] = "noted" /\ To(p, "idle") /\ row' = "failed"
    /\ UNCHANGED <<change, err, open, owed, bad, noted, told, lied>>

Next ==
    \/ Writeback \/ Open
    \/ \E p \in Procs : Begin(p) \/ Answer(p) \/ Hear(p) \/ Record(p)
Spec == Init /\ [][Next]_vars

\* A program is told once that a change which its fsync covers is lost: until
\* then no fsync of its open says that it is on the disk.
ToldTrue == ~lied
\* If dcfs is killed now, the next start can tell by the row that the change may
\* not be on the disk. (The start forgets what was noted in memory.)
RowKept == change = "lost" => row # "none"

\* Reached (expected to be violated): the kernel has answered a program's fsync
\* with 0, and the note is all that tells it.
ToldByNoteUnreached ==
    \A p \in Programs :
      ~(pc[p] = "done" /\ p \notin bad /\ noted /\ p \notin told)
=============================================================================
