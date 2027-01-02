\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE failed_make ----------------------------
(***************************************************************************)
(* A make that failed with its name made is asked again (README.md, "The   *)
(* failed make model"; DirCacheFS::AskedAgain and TakeFailedMake). The     *)
(* source fails a create, and the name may be there. dcfs answers ESTALE   *)
(* and keeps the source's error for the thread. The kernel makes the call  *)
(* again, once: it walks to the name and looks it up, or (an overlayfs)    *)
(* sends the make again. dcfs answers that with the error it kept.         *)
(*                                                                         *)
(* Claimed: the program gets the source's error (SourcesError); the source *)
(* is asked for one call once (MadeOnce); no error is kept once its call   *)
(* has ended (NothingLeft), so no later request of the thread meets it.    *)
(*                                                                         *)
(* What the kernel sends with nobody waiting for it (a RELEASE, a read     *)
(* ahead) may come long after the call that it is for: the kernel holds    *)
(* back those beyond max_background. Such a READ names the thread, and on  *)
(* Linux 7.2 and 7.3 a RELEASE and a WRITE do too.                         *)
(* Pinned: FuseReplyFactsTest.ARequestPassesTheClosesBeyondMaxBackground   *)
(*                                                                         *)
(* Left out: a thread that is killed before its call is made again (the    *)
(* error it leaves waits for a thread of its number, followups F3207); any *)
(* other request of the thread, which drops the error; a make that fails   *)
(* with the name absent, which is not asked again.                         *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Threads,
    MaxLate,    \* how many of a thread's requests may be on their way late
    Bugs        \* the rules left out (known_bugs/failed_make_*), of:
                \*  "late_drops": a late request drops its thread's error
                \*  "walk_drops": so does a request of the walk to the name
                \*  "one_for_all": one error is kept, of whatever thread

VARIABLES
    call,     \* each thread's make: "none", "sent", "again" (answered ESTALE,
              \* and to be made again), or "over"
    made,     \* how often the source was asked for it
    got,      \* what the program was told: "none", "source", "exists"
    late,     \* how many of the thread's requests come late
    kept      \* the threads whose error dcfs keeps

vars == <<call, made, got, late, kept>>

ASSUME IsFiniteSet(Threads) /\ MaxLate \in Nat

TypeOK ==
    /\ call \in [Threads -> {"none", "sent", "again", "over"}]
    /\ made \in [Threads -> 0..2]
    /\ got \in [Threads -> {"none", "source", "exists"}]
    /\ late \in [Threads -> 0..MaxLate]
    /\ kept \subseteq Threads

Init ==
    /\ call = [t \in Threads |-> "none"]
    /\ made = [t \in Threads |-> 0]
    /\ got = [t \in Threads |-> "none"]
    /\ late = [t \in Threads |-> 0]
    /\ kept = {}

\* A file is closed, or read ahead: nobody waits for what the kernel sends.
SendLate(t) ==
    /\ call[t] \in {"none", "over"} /\ late[t] < MaxLate
    /\ late' = [late EXCEPT ![t] = @ + 1]
    /\ UNCHANGED <<call, made, got, kept>>

ServeLate(t) ==
    /\ late[t] > 0
    /\ late' = [late EXCEPT ![t] = @ - 1]
    /\ kept' = IF "late_drops" \in Bugs THEN kept \ {t} ELSE kept
    /\ UNCHANGED <<call, made, got>>

\* The program makes a name.
Call(t) ==
    /\ call[t] \in {"none", "over"}
    /\ call' = [call EXCEPT ![t] = "sent"]
    /\ made' = [made EXCEPT ![t] = 0]
    /\ got' = [got EXCEPT ![t] = "none"]
    /\ UNCHANGED <<late, kept>>

\* The source is asked, and fails with the name made.
Fail(t) ==
    /\ call' = [call EXCEPT ![t] = "again"]
    /\ made' = [made EXCEPT ![t] = @ + 1]
    /\ kept' = (IF "one_for_all" \in Bugs THEN {} ELSE kept) \cup {t}
    /\ UNCHANGED <<got, late>>

Make(t) == call[t] = "sent" /\ Fail(t)

\* What the walk to the name asks of the directories and symlinks before it.
Walk(t) ==
    /\ call[t] = "again" /\ "walk_drops" \in Bugs
    /\ kept' = kept \ {t}
    /\ UNCHANGED <<call, made, got, late>>

End(t, told) ==
    /\ call' = [call EXCEPT ![t] = "over"]
    /\ got' = [got EXCEPT ![t] = told]
    /\ kept' = kept \ {t}
    /\ UNCHANGED <<made, late>>

\* The walk ends with a LOOKUP of the name.
LookUp(t) ==
    /\ call[t] = "again"
    /\ End(t, IF t \in kept THEN "source" ELSE "exists")

\* An overlayfs makes the name again with no LOOKUP before it.
MakeAgain(t) ==
    /\ call[t] = "again"
    /\ IF t \in kept THEN End(t, "source")
       ELSE made[t] < 2 /\ Fail(t)

Next ==
    \E t \in Threads :
        \/ SendLate(t) \/ ServeLate(t)
        \/ Call(t) \/ Make(t) \/ Walk(t) \/ LookUp(t) \/ MakeAgain(t)

Spec == Init /\ [][Next]_vars

SourcesError == \A t \in Threads : got[t] # "exists"
MadeOnce == \A t \in Threads : made[t] <= 1
NothingLeft == \A t \in kept : call[t] = "again"
=============================================================================
