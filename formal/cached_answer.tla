\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE cached_answer ---------------------------
(***************************************************************************)
(* A cached answer is checked as a fill is: a second clock, and a mark    *)
(* for each file whose sets are about to change. README.md, "The cached   *)
(* answer model".                                                          *)
(*                                                                         *)
(* A read shows the database as it was at its start, and the sets in       *)
(* memory may have changed since. A look at the sets after the read is     *)
(* not enough: a hold can go between the two, and an old row would count   *)
(* as known. The guards' own clock cannot serve: a change would refuse     *)
(* its own record.                                                         *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - Two files, one request of both, two writes of a set at most (in, out *)
(*    or doubt), one plain change, one fill.                               *)
(*  - A file has a row, a disk value, and one set that the answer looks    *)
(*    at (a hold whose row could not be written, or a file open for        *)
(*    writing). The answer uses the row only when the row is known and     *)
(*    the file is not in the set.                                          *)
(*  - known is a column of the database: only a successful commit changes  *)
(*    it, or a fill, or a plain change. After a failed "in" the row still  *)
(*    says known, and only the set hides it.                               *)
(*  - A commit is visible to every Read at once. Memory follows later.     *)
(*    That gap is not a moment an answer may match.                        *)
(*  - While a file is in the set, the disk may change with no request.     *)
(*  - A plain change (setattr) marks the row unknown, writes the disk,     *)
(*    then records if nothing else of the file began. It sets no mark of   *)
(*    the second clock: one Read sees the rows as of one moment.           *)
(*  - inflight is the guards' count. A mark of the second clock is not     *)
(*    one of them.                                                         *)
(*  - A "doubt" adds to the set inside the transaction of a caller: its    *)
(*    mark ends with that, before the caller's commit. If the commit fails *)
(*    the set stays as it is. The set hides the row whatever the commit    *)
(*    makes of it, so the time between the two is a moment like others. It *)
(*    moves no guards: a fill looks at the set too. An NFS file that may   *)
(*    have a name of the client's is such (HiddenFiles::Suspect).          *)
(*  - wevent counts each in, out and fill-record of a file, so a ghost     *)
(*    can tell whether P3 had to record, with no look at a clock.          *)
(*  - The write lock is held from the first step of an in, out or doubt    *)
(*    writer to its last, and for a fill's record, a plain's first and last*)
(*    steps, and a request's second build.                                 *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Files,
    MaxWrites,
    MaxPlain,
    MaxFills,
    Bugs

BugNoCheck == "no_check" \in Bugs
BugVersionAfterRead == "version_after_read" \in Bugs
BugSetsApart == "sets_apart" \in Bugs
BugMarkAfterCommit == "mark_after_commit" \in Bugs
BugMarkEndedEarly == "mark_ended_early" \in Bugs
BugClockNotMoved == "clock_not_moved" \in Bugs
BugFailAfterUnmark == "fail_after_unmark" \in Bugs
BugSetOutNoGuard == "set_out_no_guard" \in Bugs
BugGuardsClock == "guards_clock" \in Bugs
BugOutKeepsKnown == "out_keeps_known" \in Bugs
BugOutUnmarkedBeforeCommit == "out_unmarked_before_commit" \in Bugs
BugDoubtNotMarked == "doubt_not_marked" \in Bugs
BugDoubtTakenBack == "doubt_taken_back" \in Bugs

Vals == 0..1
Unknown == 2
Answers == [Files -> 0..2]

VARIABLES
    disk, row, known, inset, marked,
    clock, touched, gclock, gtouched, inflight,
    pending, wpc, wfile, wfail, wkind, writes,
    ppc, pfile, pver, pgen, plains, wevent,
    lock, rpc, ver, snap, snapk, seenin, ans, builds,
    seen, fillpc, fillfile, fillver, fillrd, fills,
    stale, fast, slow, refused

vars == <<disk, row, known, inset, marked, clock, touched, gclock, gtouched,
          inflight, pending, wpc, wfile, wfail, wkind, writes, ppc, pfile,
          pver, pgen, plains, wevent, lock, rpc, ver, snap, snapk, seenin,
          ans, builds, seen, fillpc, fillfile, fillver, fillrd, fills,
          stale, fast, slow, refused>>

AnswerOf(rw, kn, ins) ==
    [f \in Files |-> IF kn[f] /\ ~ins[f] THEN rw[f] ELSE Unknown]

NowAnswer == AnswerOf(row, known, inset)

Moved(f, v) == touched[f] > v

Busy(f) == inflight[f] > 0

CanFill(f, v) == ~Busy(f) /\ gtouched[f] <= v

MaxClock == 2 * MaxWrites + 3 * MaxPlain + MaxFills + 6

MaxEvents == 2 * MaxWrites + MaxFills

IdleWriter ==
    /\ wpc = "idle" /\ pending = "none" /\ lock = "none"
    /\ writes < MaxWrites

NeedCommit ==
    \/ wkind = "in"
    \/ wkind = "out" /\ known[wfile] /\ ~BugOutUnmarkedBeforeCommit

SeenNow ==
    IF pending = "none" THEN {NowAnswer} ELSE {}

-----------------------------------------------------------------------------
(* The in/out writer: mark, commit, then memory.                           *)

MarkFiles(f) ==
    marked' = [marked EXCEPT ![f] = TRUE]

GuardStart(f) ==
    /\ inflight' = [inflight EXCEPT ![f] = @ + 1]
    /\ gclock' = gclock + 1
    /\ gtouched' = [gtouched EXCEPT ![f] = gclock + 1]

GuardEnd(f) ==
    /\ inflight' = [inflight EXCEPT ![f] = @ - 1]
    /\ gclock' = gclock + 1
    /\ gtouched' = [gtouched EXCEPT ![f] = gclock + 1]

NoteEvent(f) ==
    wevent' = [wevent EXCEPT ![f] = @ + 1]

\* An open for writing or a hold, the last such open ending, or a doubt.
StartWrite(f, kind, fail) ==
    /\ IdleWriter
    /\ kind = "in" => ~inset[f]
    /\ kind = "out" => inset[f]
    /\ fail => kind # "out" \/ known[f]
    /\ lock' = "w" /\ wfile' = f
    /\ wkind' = kind /\ wfail' = fail /\ writes' = writes + 1
    /\ IF kind = "doubt"
       THEN UNCHANGED <<inflight, gclock, gtouched, wevent>>
       ELSE GuardStart(f) /\ NoteEvent(f)
    /\ IF kind # "doubt" /\ BugMarkAfterCommit
       THEN /\ wpc' = "started"
            /\ UNCHANGED marked
       ELSE /\ wpc' = "marked"
            /\ IF kind = "doubt" /\ BugDoubtNotMarked
               THEN UNCHANGED marked
               ELSE MarkFiles(f)
    /\ UNCHANGED <<disk, row, known, inset, clock, touched, pending,
                   ppc, pfile, pver, pgen, plains, rpc, ver, snap, snapk,
                   seenin, ans, builds, seen, fillpc, fillfile, fillver,
                   fillrd, fills, stale, fast, slow, refused>>

CommitOk ==
    /\ wpc \in {"marked", "started"} /\ lock = "w" /\ ~wfail
    /\ NeedCommit
    /\ pending' = "ok"
    /\ wpc' = "committed"
    /\ IF wkind = "in" \/ ~BugOutKeepsKnown
       THEN known' = [known EXCEPT ![wfile] = FALSE]
       ELSE UNCHANGED known
    /\ UNCHANGED <<disk, row, marked, inflight, gclock, gtouched, inset,
                   clock, touched, wfile, wfail, wkind, writes, ppc, pfile,
                   pver, pgen, plains, wevent, lock, rpc, ver, snap, snapk,
                   seenin, ans, builds, seen, fillpc, fillfile, fillver,
                   fillrd, fills, stale, fast, slow, refused>>

CommitFail ==
    /\ wpc \in {"marked", "started"} /\ lock = "w" /\ wfail
    /\ NeedCommit
    /\ pending' = "fail" /\ wpc' = "committed"
    /\ UNCHANGED <<disk, row, known, marked, inflight, gclock, gtouched,
                   inset, clock, touched, wfile, wfail, wkind, writes, ppc,
                   pfile, pver, pgen, plains, wevent, lock, rpc, ver, snap,
                   snapk, seenin, ans, builds, seen, fillpc, fillfile,
                   fillver, fillrd, fills, stale, fast, slow, refused>>

Commit == CommitOk \/ CommitFail

\* The bug marks only after the commit is visible.
MarkAfterCommit ==
    /\ BugMarkAfterCommit
    /\ wpc \in {"started", "committed"} /\ lock = "w" /\ ~marked[wfile]
    /\ MarkFiles(wfile)
    /\ UNCHANGED <<disk, row, known, inset, clock, touched, gclock, gtouched,
                   inflight, pending, wpc, wfile, wfail, wkind, writes, ppc,
                   pfile, pver, pgen, plains, wevent, lock, rpc, ver, snap,
                   snapk, seenin, ans, builds, seen, fillpc, fillfile,
                   fillver, fillrd, fills, stale, fast, slow, refused>>

EndMark(f) ==
    /\ marked' = [marked EXCEPT ![f] = FALSE]
    /\ IF BugClockNotMoved
       THEN UNCHANGED <<clock, touched>>
       ELSE /\ clock' = clock + 1
            /\ touched' = [touched EXCEPT ![f] = clock + 1]

NextInset ==
    [inset EXCEPT ![wfile] =
        IF pending = "fail" /\ wkind = "out" THEN TRUE
        ELSE IF wkind = "out" THEN FALSE
        ELSE TRUE]

ApplyMemory ==
    /\ inset' = NextInset
    /\ inflight' = [inflight EXCEPT ![wfile] = @ - 1]
    /\ NoteEvent(wfile)
    /\ IF wkind = "out" /\ BugSetOutNoGuard
       THEN UNCHANGED <<gclock, gtouched>>
       ELSE /\ gclock' = gclock + 1
            /\ gtouched' = [gtouched EXCEPT ![wfile] = gclock + 1]

OutNoCommitReady ==
    /\ wkind = "out" /\ ~known[wfile] /\ pending = "none"
    /\ wpc \in {"marked", "started"}

\* Sets change, the mark ends and the clock moves, one step. After a
\* failed "in" the set gets unmarked_holds. A removal with no row
\* change moves the guards too. An "out" whose row is already unknown
\* has no commit, only this step.
ChangeMemory ==
    /\ lock = "w" /\ marked[wfile]
    /\ \/ /\ wpc = "committed" /\ pending \in {"ok", "fail"}
       \/ OutNoCommitReady
    /\ IF (pending = "fail" /\ BugFailAfterUnmark) \/ BugMarkEndedEarly
       THEN /\ EndMark(wfile)
            /\ wpc' = "unmarked"
            /\ UNCHANGED <<inset, gclock, gtouched, inflight, lock, pending,
                           seen, wevent>>
       ELSE /\ ApplyMemory
            /\ EndMark(wfile)
            /\ wpc' = "idle" /\ lock' = "none" /\ pending' = "none"
            /\ seen' = seen \cup {AnswerOf(row, known, NextInset)}
    /\ UNCHANGED <<disk, row, known, wfile, wfail, wkind, writes, ppc, pfile,
                   pver, pgen, plains, rpc, ver, snap, snapk, seenin, ans,
                   builds, fillpc, fillfile, fillver, fillrd, fills, stale,
                   fast, slow, refused>>

\* The bug ends the mark, then puts the failure in the set.
FailSetAfterUnmark ==
    /\ BugFailAfterUnmark
    /\ wpc = "unmarked" /\ lock = "w" /\ pending = "fail"
    /\ inset' = [inset EXCEPT ![wfile] = TRUE]
    /\ GuardEnd(wfile)
    /\ NoteEvent(wfile)
    /\ wpc' = "idle" /\ lock' = "none" /\ pending' = "none"
    /\ seen' = seen \cup {AnswerOf(row, known,
           [inset EXCEPT ![wfile] = TRUE])}
    /\ UNCHANGED <<disk, row, known, marked, clock, touched, wfile, wfail,
                   wkind, writes, ppc, pfile, pver, pgen, plains, rpc, ver,
                   snap, snapk, seenin, ans, builds, fillpc, fillfile,
                   fillver, fillrd, fills, stale, fast, slow, refused>>

\* The bug ends the mark and moves the clock, then changes memory.
MemoryAfterUnmark ==
    /\ BugMarkEndedEarly
    /\ wpc = "unmarked" /\ lock = "w"
    /\ ApplyMemory
    /\ wpc' = "idle" /\ lock' = "none" /\ pending' = "none"
    /\ seen' = seen \cup {AnswerOf(row, known, NextInset)}
    /\ UNCHANGED <<disk, row, known, marked, clock, touched, wfile, wfail,
                   wkind, writes, ppc, pfile, pver, pgen, plains, rpc, ver,
                   snap, snapk, seenin, ans, builds, fillpc, fillfile,
                   fillver, fillrd, fills, stale, fast, slow, refused>>

\* A doubt enters the set and its mark ends, in the caller's transaction.
DoubtMemory ==
    /\ wpc = "marked" /\ lock = "w" /\ wkind = "doubt"
    /\ inset' = [inset EXCEPT ![wfile] = TRUE]
    /\ IF BugDoubtNotMarked
       THEN UNCHANGED <<marked, clock, touched>>
       ELSE EndMark(wfile)
    /\ wpc' = "doubted"
    /\ seen' = seen \cup {AnswerOf(row, known,
           [inset EXCEPT ![wfile] = TRUE])}
    /\ UNCHANGED <<disk, row, known, gclock, gtouched, inflight, pending,
                   wfile, wfail, wkind, writes, ppc, pfile, pver, pgen,
                   plains, wevent, lock, rpc, ver, snap, snapk, seenin, ans,
                   builds, fillpc, fillfile, fillver, fillrd, fills, stale,
                   fast, slow, refused>>

\* The caller's commit. It may have recorded anything of the row, or marked
\* it unknown. If it fails, the rows and the set stay as they are.
DoubtCommit ==
    /\ wpc = "doubted" /\ lock = "w"
    /\ IF wfail
       THEN UNCHANGED <<row, known>>
       ELSE \/ /\ known' = [known EXCEPT ![wfile] = FALSE]
               /\ UNCHANGED row
            \/ \E v \in Vals :
                 /\ row' = [row EXCEPT ![wfile] = v]
                 /\ known' = [known EXCEPT ![wfile] = TRUE]
    /\ IF wfail /\ BugDoubtTakenBack
       THEN inset' = [inset EXCEPT ![wfile] = FALSE]
       ELSE UNCHANGED inset
    /\ seen' = seen \cup {AnswerOf(row', known', inset')}
    /\ wpc' = "idle" /\ lock' = "none"
    /\ UNCHANGED <<disk, marked, clock, touched, gclock, gtouched, inflight,
                   pending, wfile, wfail, wkind, writes, ppc, pfile, pver,
                   pgen, plains, wevent, rpc, ver, snap, snapk, seenin, ans,
                   builds, fillpc, fillfile, fillver, fillrd, fills, stale,
                   fast, slow, refused>>

\* The bug takes a file out of the set as a doubt is put in: its mark ends
\* before the commit. What follows a failed commit is as it should be.
OutMemoryFirst ==
    /\ BugOutUnmarkedBeforeCommit
    /\ wpc = "marked" /\ lock = "w" /\ wkind = "out" /\ known[wfile]
    /\ ApplyMemory
    /\ EndMark(wfile)
    /\ wpc' = "removed"
    /\ pending' = IF wfail THEN "fail" ELSE "ok"
    /\ UNCHANGED <<disk, row, known, wfile, wfail, wkind, writes, ppc, pfile,
                   pver, pgen, plains, lock, rpc, ver, snap, snapk, seenin,
                   ans, builds, seen, fillpc, fillfile, fillver, fillrd,
                   fills, stale, fast, slow, refused>>

CommitAfterOut ==
    /\ BugOutUnmarkedBeforeCommit
    /\ wpc = "removed" /\ lock = "w"
    /\ IF wfail
       THEN /\ inset' = [inset EXCEPT ![wfile] = TRUE]
            /\ UNCHANGED known
       ELSE /\ known' = [known EXCEPT ![wfile] = FALSE]
            /\ UNCHANGED inset
    /\ seen' = seen \cup {AnswerOf(row, known', inset')}
    /\ wpc' = "idle" /\ lock' = "none" /\ pending' = "none"
    /\ UNCHANGED <<disk, row, marked, clock, touched, gclock, gtouched,
                   inflight, wfile, wfail, wkind, writes, ppc, pfile, pver,
                   pgen, plains, wevent, rpc, ver, snap, snapk, seenin, ans,
                   builds, fillpc, fillfile, fillver, fillrd, fills, stale,
                   fast, slow, refused>>

\* While a file is in the set, the kernel may write with no request.
DiskWrite(f) ==
    /\ inset[f]
    /\ disk' = [disk EXCEPT ![f] = 1 - disk[f]]
    /\ UNCHANGED <<row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, lock, rpc,
                   ver, snap, snapk, seenin, ans, builds, seen, fillpc,
                   fillfile, fillver, fillrd, fills, stale, fast, slow,
                   refused>>

-----------------------------------------------------------------------------
(* A plain change: unknown, disk, then record. No mark of the second     *)
(* clock.                                                                  *)

PlainStart(f) ==
    /\ ppc = "idle" /\ plains < MaxPlain /\ lock = "none"
    /\ ppc' = "disk" /\ pfile' = f /\ plains' = plains + 1
    /\ known' = [known EXCEPT ![f] = FALSE]
    /\ GuardStart(f)
    /\ pver' = gclock + 1
    /\ pgen' = wevent[f]
    /\ seen' = IF pending = "none"
               THEN seen \cup {AnswerOf(row,
                      [known EXCEPT ![f] = FALSE], inset)}
               ELSE seen
    /\ UNCHANGED <<disk, row, inset, marked, clock, touched, pending, wpc,
                   wfile, wfail, wkind, writes, wevent, lock, rpc, ver, snap,
                   snapk, seenin, ans, builds, fillpc, fillfile, fillver,
                   fillrd, fills, stale, fast, slow, refused>>

PlainDisk ==
    /\ ppc = "disk"
    /\ disk' = [disk EXCEPT ![pfile] = 1 - disk[pfile]]
    /\ ppc' = IF BugGuardsClock THEN "mark" ELSE "record"
    /\ UNCHANGED <<row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, pfile, pver, pgen, plains, wevent, lock, rpc, ver,
                   snap, snapk, seenin, ans, builds, seen, fillpc, fillfile,
                   fillver, fillrd, fills, stale, fast, slow, refused>>

\* The bug marks with the guards' clock, in the step before the record.
PlainMark ==
    /\ BugGuardsClock
    /\ ppc = "mark"
    /\ marked' = [marked EXCEPT ![pfile] = TRUE]
    /\ gclock' = gclock + 1
    /\ gtouched' = [gtouched EXCEPT ![pfile] = gclock + 1]
    /\ ppc' = "record"
    /\ UNCHANGED <<disk, row, known, inset, clock, touched, inflight,
                   pending, wpc, wfile, wfail, wkind, writes, pfile, pver,
                   pgen, plains, wevent, lock, rpc, ver, snap, snapk, seenin,
                   ans, builds, seen, fillpc, fillfile, fillver, fillrd,
                   fills, stale, fast, slow, refused>>

PlainCanRecord ==
    /\ gtouched[pfile] <= pver
    /\ inflight[pfile] = 1
    /\ ~inset[pfile]

\* The ghost does not look at a clock: P3 had to record when no other
\* in, out or fill-record of the file began or ended since P1, and the
\* file is not in the set.
PlainShouldRecord ==
    /\ wevent[pfile] = pgen
    /\ ~inset[pfile]

PlainRecord ==
    /\ ppc = "record" /\ lock = "none"
    /\ ppc' = "idle"
    /\ IF PlainCanRecord
       THEN /\ row' = [row EXCEPT ![pfile] = disk[pfile]]
            /\ known' = [known EXCEPT ![pfile] = TRUE]
            /\ seen' = IF pending = "none"
                       THEN seen \cup {AnswerOf(
                              [row EXCEPT ![pfile] = disk[pfile]],
                              [known EXCEPT ![pfile] = TRUE],
                              inset)}
                       ELSE seen
            /\ UNCHANGED refused
       ELSE /\ UNCHANGED <<row, known>>
            /\ seen' = IF pending = "none"
                       THEN seen \cup {NowAnswer}
                       ELSE seen
            /\ refused' = (refused \/ PlainShouldRecord)
    /\ GuardEnd(pfile)
    /\ UNCHANGED <<disk, inset, marked, clock, touched, pending, wpc, wfile,
                   wfail, wkind, writes, pfile, pver, pgen, plains, wevent,
                   lock, rpc, ver, snap, snapk, seenin, ans, builds, fillpc,
                   fillfile, fillver, fillrd, fills, stale, fast, slow>>

-----------------------------------------------------------------------------
(* The request.                                                            *)

TakeVersion ==
    /\ rpc = "ver"
    /\ ver' = clock
    /\ rpc' = "read"
    /\ seen' = SeenNow
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, lock,
                   snap, snapk, seenin, ans, builds, fillpc, fillfile,
                   fillver, fillrd, fills, stale, fast, slow, refused>>

ReadRows ==
    /\ rpc = "read"
    /\ snap' = row /\ snapk' = known
    /\ rpc' = IF BugVersionAfterRead THEN "ver2"
              ELSE IF BugSetsApart THEN "checkonly"
              ELSE "check"
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, lock, ver,
                   seenin, ans, builds, seen, fillpc, fillfile, fillver,
                   fillrd, fills, stale, fast, slow, refused>>

TakeVersionLate ==
    /\ BugVersionAfterRead /\ rpc = "ver2"
    /\ ver' = clock /\ rpc' = "check"
    /\ seen' = SeenNow
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, lock,
                   snap, snapk, seenin, ans, builds, fillpc, fillfile,
                   fillver, fillrd, fills, stale, fast, slow, refused>>

CheckOk ==
    BugNoCheck \/ \A f \in Files : ~marked[f] /\ ~Moved(f, ver)

LookAndCheck ==
    /\ rpc = "check"
    /\ builds' = builds + 1
    /\ IF CheckOk
       THEN /\ ans' = AnswerOf(snap, snapk, inset)
            /\ rpc' = "reply"
            /\ UNCHANGED seenin
       ELSE /\ rpc' = "lock"
            /\ UNCHANGED <<ans, seenin>>
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, lock, ver,
                   snap, snapk, fillpc, fillfile, fillver, fillrd, fills,
                   stale, fast, slow, refused, seen>>

\* The bug checks marks and the clock, then looks at the sets.
CheckOnly ==
    /\ BugSetsApart /\ rpc = "checkonly"
    /\ builds' = builds + 1
    /\ rpc' = IF CheckOk THEN "look" ELSE "lock"
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, lock, ver,
                   snap, snapk, seenin, ans, seen, fillpc, fillfile, fillver,
                   fillrd, fills, stale, fast, slow, refused>>

LookSets ==
    /\ BugSetsApart /\ rpc = "look"
    /\ seenin' = inset
    /\ ans' = AnswerOf(snap, snapk, inset)
    /\ rpc' = "reply"
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, lock, ver,
                   snap, snapk, builds, seen, fillpc, fillfile, fillver,
                   fillrd, fills, stale, fast, slow, refused>>

TakeLock ==
    /\ rpc = "lock" /\ lock = "none"
    /\ lock' = "r" /\ rpc' = "rebuild"
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, ver, snap,
                   snapk, seenin, ans, builds, seen, fillpc, fillfile,
                   fillver, fillrd, fills, stale, fast, slow, refused>>

\* Under the write lock nothing can move, so the second build is the
\* rows and the sets as they are.
Rebuild ==
    /\ rpc = "rebuild" /\ lock = "r"
    /\ builds' = builds + 1
    /\ ans' = NowAnswer
    /\ rpc' = "reply" /\ lock' = "none"
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, ver, snap,
                   snapk, seenin, seen, fillpc, fillfile, fillver, fillrd,
                   fills, stale, fast, slow, refused>>

Reply ==
    /\ rpc = "reply"
    /\ rpc' = "done"
    /\ fast' = (fast \/ builds = 1)
    /\ slow' = (slow \/ builds = 2)
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, lock, ver,
                   snap, snapk, seenin, ans, builds, seen, fillpc, fillfile,
                   fillver, fillrd, fills, stale, refused>>

-----------------------------------------------------------------------------
(* A fill: the guards' clock, the disk, then a record of what has not     *)
(* changed.                                                                *)

FillStart(f) ==
    /\ fillpc = "idle" /\ fills < MaxFills
    /\ fillpc' = "disk" /\ fillfile' = f /\ fillver' = gclock
    /\ fills' = fills + 1
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, lock, rpc,
                   ver, snap, snapk, seenin, ans, builds, seen, fillrd,
                   stale, fast, slow, refused>>

FillRead ==
    /\ fillpc = "disk"
    /\ fillrd' = disk[fillfile]
    /\ fillpc' = "lock"
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, lock, rpc,
                   ver, snap, snapk, seenin, ans, builds, seen, fillfile,
                   fillver, fills, stale, fast, slow, refused>>

FillTakeLock ==
    /\ fillpc = "lock" /\ lock = "none"
    /\ lock' = "fill" /\ fillpc' = "record"
    /\ UNCHANGED <<disk, row, known, inset, marked, clock, touched, gclock,
                   gtouched, inflight, pending, wpc, wfile, wfail, wkind,
                   writes, ppc, pfile, pver, pgen, plains, wevent, rpc, ver,
                   snap, snapk, seenin, ans, builds, seen, fillfile, fillver,
                   fillrd, fills, stale, fast, slow, refused>>

FillRecord ==
    /\ fillpc = "record" /\ lock = "fill"
    /\ fillpc' = "idle" /\ lock' = "none"
    /\ NoteEvent(fillfile)
    /\ IF CanFill(fillfile, fillver) /\ ~inset[fillfile]
       THEN /\ row' = [row EXCEPT ![fillfile] = fillrd]
            /\ known' = [known EXCEPT ![fillfile] = TRUE]
            /\ stale' = (stale \/ fillrd # disk[fillfile])
            /\ seen' = IF pending = "none"
                       THEN seen \cup {AnswerOf(
                              [row EXCEPT ![fillfile] = fillrd],
                              [known EXCEPT ![fillfile] = TRUE],
                              inset)}
                       ELSE seen
       ELSE /\ UNCHANGED <<row, known, stale>>
            /\ seen' = IF pending = "none" THEN seen \cup {NowAnswer}
                       ELSE seen
    /\ UNCHANGED <<disk, inset, marked, clock, touched, gclock, gtouched,
                   inflight, pending, wpc, wfile, wfail, wkind, writes, ppc,
                   pfile, pver, pgen, plains, rpc, ver, snap, snapk, seenin,
                   ans, builds, fillfile, fillver, fillrd, fills, fast, slow,
                   refused>>

-----------------------------------------------------------------------------

Init ==
    /\ disk = [f \in Files |-> 0]
    /\ row = disk /\ known = [f \in Files |-> TRUE]
    /\ inset = [f \in Files |-> FALSE]
    /\ marked = [f \in Files |-> FALSE]
    /\ clock = 0 /\ touched = [f \in Files |-> 0]
    /\ gclock = 0 /\ gtouched = [f \in Files |-> 0]
    /\ inflight = [f \in Files |-> 0]
    /\ pending = "none" /\ wpc = "idle" /\ wfile = CHOOSE f \in Files : TRUE
    /\ wfail = FALSE /\ wkind = "in" /\ writes = 0
    /\ ppc = "idle" /\ pfile = wfile /\ pver = 0 /\ pgen = 0 /\ plains = 0
    /\ wevent = [f \in Files |-> 0]
    /\ lock = "none"
    /\ rpc = IF BugVersionAfterRead THEN "read" ELSE "ver"
    /\ ver = 0
    /\ snap = row /\ snapk = known
    /\ seenin = inset
    /\ ans = NowAnswer
    /\ builds = 0
    /\ seen = {NowAnswer}
    /\ fillpc = "idle" /\ fillfile = wfile /\ fillver = 0 /\ fillrd = 0
    /\ fills = 0
    /\ stale = FALSE /\ fast = FALSE /\ slow = FALSE /\ refused = FALSE

Next ==
    \/ \E f \in Files :
         \/ StartWrite(f, "in", FALSE)
         \/ StartWrite(f, "in", TRUE)
         \/ StartWrite(f, "out", FALSE)
         \/ StartWrite(f, "out", TRUE)
         \/ StartWrite(f, "doubt", FALSE)
         \/ StartWrite(f, "doubt", TRUE)
         \/ DiskWrite(f)
         \/ FillStart(f)
         \/ PlainStart(f)
    \/ Commit \/ MarkAfterCommit \/ ChangeMemory
    \/ FailSetAfterUnmark \/ MemoryAfterUnmark
    \/ DoubtMemory \/ DoubtCommit \/ OutMemoryFirst \/ CommitAfterOut
    \/ PlainDisk \/ PlainMark \/ PlainRecord
    \/ TakeVersion \/ ReadRows \/ TakeVersionLate
    \/ LookAndCheck \/ CheckOnly \/ LookSets
    \/ TakeLock \/ Rebuild \/ Reply
    \/ FillRead \/ FillTakeLock \/ FillRecord

Fairness ==
    /\ WF_vars(TakeVersion) /\ WF_vars(ReadRows) /\ WF_vars(TakeVersionLate)
    /\ WF_vars(LookAndCheck) /\ WF_vars(CheckOnly) /\ WF_vars(LookSets)
    /\ WF_vars(TakeLock) /\ WF_vars(Rebuild) /\ WF_vars(Reply)
    /\ WF_vars(Commit) /\ WF_vars(MarkAfterCommit) /\ WF_vars(ChangeMemory)
    /\ WF_vars(FailSetAfterUnmark) /\ WF_vars(MemoryAfterUnmark)
    /\ WF_vars(DoubtMemory) /\ WF_vars(DoubtCommit)
    /\ WF_vars(OutMemoryFirst) /\ WF_vars(CommitAfterOut)
    /\ WF_vars(PlainDisk) /\ WF_vars(PlainMark) /\ WF_vars(PlainRecord)
    /\ WF_vars(FillRead) /\ WF_vars(FillTakeLock) /\ WF_vars(FillRecord)

Spec == Init /\ [][Next]_vars
FairSpec == Spec /\ Fairness

-----------------------------------------------------------------------------
(* Properties.                                                             *)

TypeOK ==
    /\ disk \in [Files -> Vals] /\ row \in [Files -> Vals]
    /\ known \in [Files -> BOOLEAN] /\ inset \in [Files -> BOOLEAN]
    /\ marked \in [Files -> BOOLEAN]
    /\ clock \in 0..MaxClock /\ gclock \in 0..MaxClock
    /\ touched \in [Files -> 0..MaxClock]
    /\ gtouched \in [Files -> 0..MaxClock]
    /\ inflight \in [Files -> 0..(MaxWrites + MaxPlain)]
    /\ pending \in {"none", "ok", "fail"}
    /\ wpc \in {"idle", "started", "marked", "committed", "unmarked",
                "doubted", "removed"}
    /\ ppc \in {"idle", "disk", "mark", "record"}
    /\ wevent \in [Files -> 0..MaxEvents]
    /\ pgen \in 0..MaxEvents
    /\ lock \in {"none", "w", "r", "fill"}
    /\ rpc \in {"ver", "ver2", "read", "check", "checkonly", "look",
                "lock", "rebuild", "reply", "done"}
    /\ builds \in 0..3
    /\ seen \subseteq Answers

\* The answer equals rows and sets as of one consistent moment of the
\* request. A commit whose memory has not followed is not such a moment.
AnswerIsAMoment ==
    rpc = "done" => ans \in seen

\* A known row that the set does not hide is the disk, also while the
\* file is marked, once memory has followed the commit.
NothingStale ==
    /\ ~stale
    /\ pending = "none" =>
         (\A f \in Files : known[f] /\ ~inset[f] => row[f] = disk[f])

\* The request never builds more than twice.
AtMostTwoBuilds == builds <= 2

\* A change records what it wrote.
ChangeRecords == ~refused

RequestAnswers == <>(rpc = "done")

FastUnreached == ~fast
SlowUnreached == ~slow
=============================================================================
