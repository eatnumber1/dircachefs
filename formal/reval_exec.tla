\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE reval_exec -----------------------------
(***************************************************************************)
(* An exec of F THROUGH dcfs beside programs that write F (row F4243), on  *)
(* the files of the revalidation model. README.md, "An exec beside a       *)
(* writer", explains it.                                                   *)
(*                                                                         *)
(* Natively the kernel refuses an exec (ETXTBSY) while anyone may write    *)
(* the file: an open for writing counts in the inode, and so does a shared *)
(* mapping, which lives on after the close. Through dcfs there are two     *)
(* inodes. The FUSE inode counts the opens of programs. A mapping counts   *)
(* there too, unless the kernel opens backing files itself (passthrough):  *)
(* then it is of the backing file, and counts in the backing inode alone.  *)
(* The kernel asks only the FUSE inode, so dcfs asks about the backing one *)
(* when it handles the exec's OPEN.                                        *)
(*                                                                         *)
(* So both an exec and an open for writing are several steps here, where   *)
(* reval.tla has one: what another thread may do in between is the point.  *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - F's mode and flags allow everything, D is empty, nothing changes.    *)
(*  - Writers open without O_APPEND. One program is started at a time.     *)
(*  - An open of access mode 3 is none of them: the kernel gives it no     *)
(*    FMODE_WRITE, and it counts in neither inode. dcfs must not count it  *)
(*    as a writer here either.                                             *)
(*  - Without passthrough a mapping keeps its FUSE file open, and the last *)
(*    close(2) here is the munmap(2).                                      *)
(*  - The handlers of one object do not overlap. Today one thread runs     *)
(*    them; several threads, or a ring, need a mutex per object for it.    *)
(***************************************************************************)
EXTENDS reval

CONSTANTS
    Exec,           \* the handle of Handles that the exec's OPEN gets
    OnNfs,          \* SOURCE is on NFS: dcfs keeps its write fd beside
                    \* passthrough too (flushes_at_close). It asks with
                    \* execveat(2), AT_EXECVE_CHECK, and elsewhere with a read
                    \* lease: one step here, as no writer's open meets either.
                    \* So both file systems have as many states.
    ReleaseInOrder, \* with passthrough, a RELEASE is handled before an OPEN
                    \* that began after the close: so with one thread on
                    \* /dev/fuse, and no more waiting than max_background
                    \* (CloseOrder::kKept). On a local file system that is
                    \* the kernel's 12 today, and the code has to raise it
                    \* before this rule. Never without passthrough: a
                    \* readahead on its way holds the RELEASE back
                    \* (fs/fuse/file.c:fuse_send_readpages)
    \* Bugs (known_bugs/reval_exec_*):
    BugNotAsked,    \* dcfs does not ask (before F4243)
    BugAskedOnlyWithPassthrough, \* ... or not if F's opens have none
    BugOwnFdAnswers, \* ... or also where its own write fd answers
    BugNotCounted,  \* ... or beside a writer that it has counted
    BugBlindBesideOwnFd \* ... or it neither counts nor asks beside its own
                    \* write fd, with passthrough too

VARIABLES
    pass,   \* whether the kernel opens backing files of F itself: one answer
            \* for all the opens that there are (BackingFile::backing_id)
    st,     \* st[h]: how far h's open for writing is: "none", "begun" (the
            \* FUSE inode counts it, dcfs has its OPEN), "answered" (the
            \* kernel has dcfs's reply), "has" (open(2) has returned)
    mapped, \* a program has F mapped to write, by the backing file
    ex,     \* the exec: see NoExec
    clash   \* an open for writing failed on dcfs's own question (history)

execVars == <<pass, st, mapped, ex, clash>>

\* st: "none", "begun" (dcfs has its OPEN), "asking" (dcfs asks the kernel
\* about the backing file), "answered" (the kernel has dcfs's reply),
\* "runs", "refused" (ETXTBSY).
\* ahead: the closes before it whose RELEASE has to be handled first.
\* pass: what the file that its OPEN makes, if there is none, gets for `pass`.
\* busy: whether dcfs is going to refuse it. denies: whether the kernel grants
\* dcfs's question, and keeps writers from the backing file while it lasts.
\* blind: dcfs did not ask, and a mapping was there (history).
\* after: dcfs has handled a writer's OPEN since (history).
\* always, never: whether a program could write F all the time since the
\* exec began, and whether none could at any time (history).
NoExec == [st |-> "none", ahead |-> {}, pass |-> FALSE, busy |-> FALSE,
           denies |-> FALSE, blind |-> FALSE, after |-> FALSE, always |-> FALSE, never |-> FALSE]

ExecTypeOK ==
    /\ TypeOK
    /\ pass \in BOOLEAN /\ mapped \in BOOLEAN /\ clash \in BOOLEAN
    /\ st \in [Handles -> {"none", "begun", "answered", "has"}]
    /\ ex \in [st : {"none", "begun", "asking", "answered", "runs",
                     "refused"},
               ahead : SUBSET Handles, pass : BOOLEAN, busy : BOOLEAN,
               denies : BOOLEAN, blind : BOOLEAN, after : BOOLEAN, always : BOOLEAN, never : BOOLEAN]

-----------------------------------------------------------------------------

\* The count of the FUSE inode, from the start of open(2) until close(2).
FuseWriters == {h \in Handles : st[h] # "none"}
CanWrite == mapped \/ \E h \in Handles : st[h] = "has"
\* The count of the backing inode: dcfs's own write fd, mappings, and the
\* files that the kernel opened for programs.
BackingWritten ==
    wfd # None \/ mapped \/ (pass /\ \E h \in Handles : st[h] = "has")

\* A handler for F runs only when no other does.
Idle == ex.st # "asking"

InExec == ex.st \in {"begun", "asking", "answered"}
\* The exec after a step to e, with its history. (Last in its action: it
\* reads the other variables' next values.)
ExecIs(e) ==
    ex' = [e EXCEPT !.always = @ /\ CanWrite',
                    !.never = @ /\ ~mapped' /\ FuseWriters' = {}]
ExecKept == IF InExec THEN ExecIs(ex) ELSE UNCHANGED ex

\* What a handled OPEN leaves in `pass`.
PassIs(p) == pass' = IF Held(sfd) THEN pass ELSE p
\* reval.tla's sfd.pt is passthrough without a write fd: never on NFS.
Fits(p) == IF OnNfs THEN ~sfd'.pt ELSE sfd'.pt = p

-----------------------------------------------------------------------------
(* A program that writes F.                                                *)

\* open(2) begins: refused here while the program runs.
WriterBegins(h) ==
    /\ h # Exec /\ hs[h].st = "closed" /\ st[h] = "none" /\ ex.st # "runs"
    /\ st' = [st EXCEPT ![h] = "begun"]
    /\ UNCHANGED <<fileVars, pass, mapped, clash>>
    /\ ExecKept

\* dcfs handles its OPEN, and has its own write fd before it replies.
WriterHandled(h) ==
    /\ st[h] = "begun" /\ Idle
    /\ \E p \in BOOLEAN :
         /\ OpenF(h, "w")
         /\ PassIs(p)
         /\ Held(sfd) \/ Fits(p)
    /\ st' = [st EXCEPT ![h] = "answered"]
    /\ UNCHANGED <<mapped, clash>>
    /\ IF InExec THEN ExecIs([ex EXCEPT !.after = ex.st = "answered"])
       ELSE UNCHANGED ex

\* The kernel has the reply and, with passthrough, opens the backing file, in
\* the program's own thread (fs/fuse/passthrough.c:fuse_passthrough_open).
\* While dcfs asks of a file that nobody may write, the open can fail, and the
\* program is told EIO (fs/fuse/iomode.c:fuse_file_io_open): AT_EXECVE_CHECK
\* denies writers, and for the end of a read lease neither an open with
\* O_NONBLOCK waits nor one that a signal ends (fs/locks.c:__break_lease).
WriterOpened(h) ==
    /\ st[h] = "answered"
    /\ LET denied == pass /\ ex.st = "asking" /\ ex.denies
       IN /\ st' = [st EXCEPT ![h] = IF denied THEN "none" ELSE "has"]
          /\ clash' = (clash \/ denied)
          /\ IF denied THEN CloseF(h) ELSE UNCHANGED fileVars
    /\ UNCHANGED <<pass, mapped>>
    /\ ExecKept

Map(h) ==
    /\ st[h] = "has" /\ pass /\ ~mapped
    /\ mapped' = TRUE
    /\ UNCHANGED <<fileVars, pass, st, clash>>
    /\ ExecKept
Unmap ==
    /\ mapped /\ mapped' = FALSE
    /\ UNCHANGED <<fileVars, pass, st, clash>>
    /\ ExecKept

\* close(2): the RELEASE is queued, then the counts go down.
WriterCloses(h) ==
    /\ st[h] = "has"
    /\ CloseF(h)
    /\ st' = [st EXCEPT ![h] = "none"]
    /\ UNCHANGED <<pass, mapped, clash>>
    /\ ExecKept

Released(h) ==
    /\ hs[h].st = "closing" /\ Idle
    /\ ReleaseF(h)
    /\ UNCHANGED <<pass, st, mapped, clash>>
    /\ IF InExec THEN ExecIs([ex EXCEPT !.ahead = @ \ {h}]) ELSE UNCHANGED ex

-----------------------------------------------------------------------------
(* The exec.                                                               *)

ExecBegins ==
    /\ ex.st = "none" /\ hs[Exec].st = "closed"
    /\ UNCHANGED <<fileVars, pass, st, mapped, clash>>
    /\ ExecIs([NoExec EXCEPT
                 !.st = "begun",
                 !.ahead = {h \in Handles : pass /\ hs[h].st = "closing"},
                 !.always = CanWrite,
                 !.never = ~mapped /\ FuseWriters = {}])

\* dcfs handles its OPEN. With passthrough it refuses beside a writer that it
\* has counted (an OPEN answered, no RELEASE), and asks nothing: the kernel's
\* open of the backing file may be on its way, and would meet the question.
\* Without one it asks: what is left is a mapping. It does so without
\* passthrough too, as a mapping may be of an earlier open that had it. But not
\* if it has its write fd then: that would answer, also after the close of the
\* writer that it is kept for, and the FUSE inode counts that writer.
ExecAsks ==
    /\ ex.st = "begun"
    /\ ReleaseInOrder => ex.ahead = {}
    /\ UNCHANGED <<fileVars, pass, st, mapped, clash>>
    /\ \E p \in (IF Held(sfd) THEN {pass} ELSE BOOLEAN) :
         LET asks == /\ ~BugNotAsked
                     /\ wfd = None \/ ~BugBlindBesideOwnFd
                     /\ \/ p
                        \/ /\ ~BugAskedOnlyWithPassthrough
                           /\ wfd = None \/ BugOwnFdAnswers
             counted == p /\ Writers # {} /\ ~BugNotCounted
         IN ExecIs([ex EXCEPT !.st = "asking", !.pass = p,
                              !.busy = asks /\ (counted \/ BackingWritten),
                              !.denies = asks /\ ~counted /\ ~BackingWritten,
                              !.blind = ~p /\ wfd # None /\ mapped])

\* The question is over, and dcfs replies.
ExecHandled ==
    /\ ex.st = "asking"
    /\ IF ex.busy THEN UNCHANGED <<fileVars, pass>>
       ELSE /\ OpenF(Exec, "r")
            /\ PassIs(ex.pass)
            /\ Held(sfd) \/ Fits(ex.pass)
    /\ UNCHANGED <<st, mapped, clash>>
    /\ ExecIs([ex EXCEPT !.st = IF ex.busy THEN "refused" ELSE "answered"])

\* The kernel looks at the FUSE inode's count, and from here on denies
\* writers there (fs/exec.c:do_open_execat).
ExecStarts ==
    /\ ex.st = "answered"
    /\ LET refused == FuseWriters # {}
       IN /\ IF refused THEN CloseF(Exec) ELSE UNCHANGED fileVars
          /\ UNCHANGED <<pass, st, mapped, clash>>
          /\ ExecIs([ex EXCEPT !.st = IF refused THEN "refused" ELSE "runs"])

ExecEnds ==
    /\ ex.st \in {"runs", "refused"}
    /\ IF ex.st = "runs" THEN CloseF(Exec) ELSE UNCHANGED fileVars
    /\ UNCHANGED <<pass, st, mapped, clash>>
    /\ ex' = NoExec

-----------------------------------------------------------------------------

ExecInit ==
    /\ Init
    /\ bF = [w |-> TRUE, imm |-> FALSE, app |-> FALSE]
    /\ cF = Known(TRUE) /\ kAttr = Known(TRUE)
    /\ bD.ents = {} /\ \A x \in Names : cD[x] = "unknown"
    /\ pass = FALSE /\ mapped = FALSE /\ clash = FALSE
    /\ st = [h \in Handles |-> "none"]
    /\ ex = NoExec

ExecNext ==
    /\ \/ \E h \in Handles :
            \/ WriterBegins(h) \/ WriterHandled(h) \/ WriterOpened(h)
            \/ Map(h) \/ WriterCloses(h) \/ Released(h)
       \/ Unmap
       \/ ExecBegins \/ ExecAsks \/ ExecHandled \/ ExecStarts \/ ExecEnds
    /\ UNCHANGED <<dirVars, changes>>

ExecSpec == ExecInit /\ [][ExecNext]_<<vars, execVars>>

-----------------------------------------------------------------------------
(* Properties. An exec beside an open or a close that overlaps it may end   *)
(* either way, as natively.                                                 *)

\* An exec is refused if a program can write F from its beginning on. The one
\* exception (limitations/reval_exec_passthrough_lost): a mapping made with
\* passthrough lives, the kernel refused it to the opens that there are now
\* (out of memory), and the last writer of those closes during the exec, or
\* has closed and its RELEASE still waits.
NoStartBesideAWriter == (ex.st = "runs" /\ ~ex.blind) => ~ex.always
NoStartWithoutException == ex.st = "runs" => ~ex.always
\* An exec is refused only if a program can write F, or is opening it to.
NoRefusalWithoutAWriter == ex.st = "refused" => ~ex.never
\* No open for writing fails because dcfs asks.
NoOpenMeetsTheQuestion == ~clash
\* Natively no program can write what runs. Here one can
\* (limitations/reval_exec_late_writer), but only if dcfs handles the writer's
\* OPEN after its answer to the exec, and the mmap and the close come before the
\* kernel's look at the FUSE inode.
NobodyWritesWhatRuns == ex.st = "runs" => ~CanWrite
OnlyALateWriterWritesWhatRuns ==
    (ex.st = "runs" /\ ~ex.blind /\ ~ex.after) => ~CanWrite
=============================================================================
