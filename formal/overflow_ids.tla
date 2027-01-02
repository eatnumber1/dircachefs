\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE overflow_ids ----------------------------
(***************************************************************************)
(* The ids by which a stat shows an owner that SOURCE's idmapped mount     *)
(* does not map change, and with them every such owner (README.md, "The    *)
(* overflow ids model"; DirCacheFS::FollowOverflowIds, ChangeOverflowIds). *)
(* No request makes that change, and nothing tells of it. A request looks  *)
(* at the ids (/proc/sys/kernel/overflowuid and overflowgid) and, if they  *)
(* are others than those that the cache goes by, forgets every owner. Then *)
(* it answers from the row, or reads the source and records what it read.  *)
(*                                                                         *)
(* The rule, which the code does not have yet (followups F4281):           *)
(* - a look that finds other ids leaves the cache with none to go by,      *)
(*   until every owner was forgotten;                                      *)
(* - what was read is recorded, and may be kept by the kernel, only if no  *)
(*   owners were forgotten since the read began, and a look after it finds *)
(*   the ids that the cache goes by (OwnersHold);                          *)
(* - a request that found other ids and could not forget records nothing.  *)
(*                                                                         *)
(* Claimed, for requests that overlap in any way, and for ids that come    *)
(* back: an answer shows an owner as the source did at some moment of the  *)
(* request (AnswersAreCurrent), and the kernel keeps none that may come to *)
(* be shown otherwise (NoneIsKept).                                        *)
(*                                                                         *)
(* Abstractions: one file, whose owner has no mapping, so that its row     *)
(* holds the ids themselves. The two ids are one value. Two things are one *)
(* step each, and the code has to make them so: the transaction that       *)
(* forgets with what changes in memory after it, and, in the transaction   *)
(* of a record, the question whether owners were forgotten with the record *)
(* itself. (The look may come a little before them: a change of the ids    *)
(* between is as one after, as the owner was read before both.)            *)
(*                                                                         *)
(* Left out: ids that were others as the source was read, and are again    *)
(* those that the cache goes by at the look, where no look of any request  *)
(* fell in between (CameBackUnseen). The kernel gives nothing to tell that *)
(* by. Also a /proc that cannot be read, of which the log warns, and       *)
(* Context::owner_is_mapped.                                               *)
(***************************************************************************)
EXTENDS FiniteSets, TLC

CONSTANTS
    Requests,
    Ids,        \* the values that the setting takes, in any order, for ever
    None,       \* no ids, or no owner yet
    Bugs        \* the rules left out (known_bugs/overflow_ids_*), of:
                \*  "no_look": nobody looks at the ids after the read
                \*  "look_forgotten": a look that finds other ids leaves the
                \*    cache with those that it has
                \*  "by_value": the ids that the cache went by as the read
                \*    began are compared, not whether owners were forgotten
                \*  "kept_by_value": the kernel keeps an owner that was read
                \*    if it is none of the ids now
                \*  "kept_from_row": and one from the row in any case
                \*  "ids_though_failed": the cache goes by the new ids also
                \*    where it could not forget
                \*  "recorded_though_failed": a request that could not forget
                \*    records what it reads as any other

VARIABLES
    kernel,   \* the ids that a stat shows
    ids,      \* those that the cache goes by (Context::overflow_ids), or None
    disk,     \* those that its last forgetting recorded (SetSourceIdMap)
    row,      \* the owner in the row
    known,    \* whether the row is used
    kept,     \* whether the kernel keeps an owner that has no mapping
    pc,       \* of each request
    looked,   \* the other ids that it found, and has not followed yet
    seen,     \* every value of the kernel's ids since it began, if it shows one
    passed,   \* whether owners were forgotten since it turned to the row or
              \* the source, or it could not forget them itself
    turned,   \* with "by_value", the ids that the cache went by then
    cached,   \* whether its answer is the row's
    mute,     \* whether it shows no owner: then it is served though a change
              \* could not be followed (EndsAnOpen), or reads with no look first
              \* (a FORGET, a side looked up, the reads of a start)
    owner,    \* what it read
    told      \* a ghost: whether a look found other ids since it turned to the
              \* source, or its own did that it could not follow

vars == <<kernel, ids, disk, row, known, kept, pc, looked, seen, passed, turned,
          cached, mute, owner, told>>

ASSUME IsFiniteSet(Requests) /\ IsFiniteSet(Ids) /\ None \notin Ids

Steps == {"none", "follow", "serve", "read", "record", "reply"}

TypeOK ==
    /\ kernel \in Ids /\ ids \in Ids \cup {None} /\ disk \in Ids
    /\ row \in Ids
    /\ known \in BOOLEAN /\ kept \in BOOLEAN
    /\ pc \in [Requests -> Steps]
    /\ looked \in [Requests -> Ids \cup {None}]
    /\ seen \in [Requests -> SUBSET Ids]
    /\ passed \in [Requests -> BOOLEAN]
    /\ turned \in [Requests -> Ids \cup {None}]
    /\ cached \in [Requests -> BOOLEAN]
    /\ mute \in [Requests -> BOOLEAN]
    /\ owner \in [Requests -> Ids \cup {None}]
    /\ told \in [Requests -> BOOLEAN]

Init ==
    /\ kernel \in Ids /\ ids = kernel /\ disk = kernel /\ row = kernel
    /\ known \in BOOLEAN
    /\ kept = FALSE
    /\ pc = [r \in Requests |-> "none"]
    /\ looked = [r \in Requests |-> None]
    /\ seen = [r \in Requests |-> {}]
    /\ passed = [r \in Requests |-> FALSE]
    /\ turned = [r \in Requests |-> None]
    /\ cached = [r \in Requests |-> FALSE]
    /\ mute = [r \in Requests |-> FALSE]
    /\ owner = [r \in Requests |-> None]
    /\ told = [r \in Requests |-> FALSE]

Goto(r, step) == pc' = [pc EXCEPT ![r] = step]
Busy(q) == pc[q] \in {"read", "record", "reply"}

\* Somebody writes the setting.
Change ==
    /\ \E new \in Ids \ {kernel} :
        /\ kernel' = new
        /\ seen' = [r \in Requests |-> IF pc[r] = "none" \/ mute[r] THEN {}
                                       ELSE seen[r] \cup {new}]
    /\ UNCHANGED <<ids, disk, row, known, kept, pc, looked, passed, turned,
                   cached, mute, owner, told>>

\* What any look does that finds other ids. `mine` is the ghost of `r`.
FoundOthers(r, mine) ==
    /\ ids' = IF "look_forgotten" \in Bugs THEN ids ELSE None
    /\ told' = [q \in Requests |-> IF q = r THEN mine ELSE told[q] \/ Busy(q)]

\* The look with which a request begins.
Look(r) ==
    /\ pc[r] = "none"
    /\ \E quiet \in BOOLEAN :
        /\ mute' = [mute EXCEPT ![r] = quiet]
        /\ seen' = [seen EXCEPT ![r] = IF quiet THEN {} ELSE {kernel}]
    /\ IF kernel = ids
       THEN Goto(r, "serve") /\ UNCHANGED <<ids, told, looked>>
       ELSE /\ FoundOthers(r, FALSE)
            /\ looked' = [looked EXCEPT ![r] = kernel]
            /\ Goto(r, "follow")
    /\ UNCHANGED <<kernel, disk, row, known, kept, passed, turned, cached,
                   owner>>

\* One that begins with none.
BeginBlind(r) ==
    /\ pc[r] = "none"
    /\ mute' = [mute EXCEPT ![r] = TRUE]
    /\ Goto(r, "serve")
    /\ UNCHANGED <<kernel, ids, disk, row, known, kept, looked, seen, passed,
                   turned, cached, owner, told>>

\* ChangeOverflowIds. Another may have followed a later change since the look:
\* then the cache goes by older ids again.
Follow(r) ==
    /\ pc[r] = "follow"
    /\ ids' = looked[r] /\ disk' = looked[r] /\ known' = FALSE
    /\ passed' = [q \in Requests |-> passed[q] \/ Busy(q)]
    /\ UNCHANGED told
    /\ looked' = [looked EXCEPT ![r] = None]
    /\ Goto(r, "serve")
    /\ UNCHANGED <<kernel, row, kept, seen, turned, cached, mute, owner>>

End(r) ==
    /\ Goto(r, "none")
    /\ looked' = [looked EXCEPT ![r] = None]
    /\ seen' = [seen EXCEPT ![r] = {}]
    /\ passed' = [passed EXCEPT ![r] = FALSE]
    /\ turned' = [turned EXCEPT ![r] = None]
    /\ cached' = [cached EXCEPT ![r] = FALSE]
    /\ mute' = [mute EXCEPT ![r] = FALSE]
    /\ owner' = [owner EXCEPT ![r] = None]

\* Its transaction fails, and so does the request, if it ends no open.
FailToFollow(r) ==
    /\ pc[r] = "follow"
    /\ ids' = IF "ids_though_failed" \in Bugs THEN looked[r] ELSE ids
    /\ IF mute[r]
       THEN /\ Goto(r, "serve")
            /\ looked' = [looked EXCEPT ![r] = None]
            /\ told' = [told EXCEPT ![r] = TRUE]
            /\ passed' = [passed EXCEPT
                            ![r] = "recorded_though_failed" \notin Bugs]
            /\ UNCHANGED <<seen, turned, cached, mute, owner>>
       ELSE End(r) /\ UNCHANGED told
    /\ UNCHANGED <<kernel, disk, row, known, kept>>

\* From the row; or a read of the source, for a fill or for the record of a
\* change that the request makes, whose phase 1 forgets the row.
Serve(r) ==
    /\ pc[r] = "serve"
    /\ turned' = IF "by_value" \in Bugs THEN [turned EXCEPT ![r] = ids]
                 ELSE turned
    /\ \/ /\ known /\ ~mute[r]
          /\ owner' = [owner EXCEPT ![r] = row]
          /\ cached' = [cached EXCEPT ![r] = TRUE]
          /\ Goto(r, "reply") /\ UNCHANGED known
       \/ /\ known' \in {known, FALSE}
          /\ Goto(r, "read") /\ UNCHANGED <<owner, cached>>
    /\ UNCHANGED <<kernel, ids, disk, row, kept, looked, seen, passed, mute,
                   told>>

Read(r) ==
    /\ pc[r] = "read"
    /\ owner' = [owner EXCEPT ![r] = kernel]
    /\ Goto(r, "record")
    /\ UNCHANGED <<kernel, ids, disk, row, known, kept, looked, seen, passed,
                   turned, cached, mute, told>>

NotForgotten(r) ==
    IF "by_value" \in Bugs THEN turned[r] = ids ELSE ~passed[r]

OwnersHold(r) == (kernel = ids \/ "no_look" \in Bugs) /\ NotForgotten(r)

\* By what happened, and not by what the rule makes of it.
CameBackUnseen(r) ==
    kernel = ids /\ owner[r] # ids /\ ~told[r] /\ ~passed[r]

\* What does not hold is not recorded, or the row is left unknown.
Record(r) ==
    /\ pc[r] = "record" /\ ~CameBackUnseen(r)
    /\ IF kernel = ids \/ "no_look" \in Bugs THEN UNCHANGED <<ids, told>>
       ELSE FoundOthers(r, TRUE)
    /\ IF OwnersHold(r)
       THEN row' = owner[r] /\ known' = TRUE
       ELSE known' \in {known, FALSE} /\ UNCHANGED row
    /\ Goto(r, "reply")
    /\ UNCHANGED <<kernel, disk, kept, looked, seen, passed, turned, cached,
                   mute, owner>>

\* The kernel keeps an owner that is none of the ids that it may be. An answer
\* from the row needs no look, as the row was read under the cache's ids.
MayKeep(r) ==
    IF cached[r]
    THEN "kept_from_row" \in Bugs \/ (ids # None /\ NotForgotten(r))
    ELSE IF "kept_by_value" \in Bugs THEN owner[r] # kernel
         ELSE OwnersHold(r)

Reply(r) ==
    /\ pc[r] = "reply" /\ ~CameBackUnseen(r)
    /\ kept' = (kept \/ (~mute[r] /\ owner[r] # ids /\ MayKeep(r)))
    /\ IF cached[r] \/ mute[r] \/ kernel = ids \/ "no_look" \in Bugs
       THEN UNCHANGED ids /\ told' = [told EXCEPT ![r] = FALSE]
       ELSE FoundOthers(r, FALSE)
    /\ End(r)
    /\ UNCHANGED <<kernel, disk, row, known>>

\* dcfs is killed or stopped. Its next start looks at the ids as a request
\* does, and forgets as one; what it reads then goes by the rule too. The kernel
\* keeps nothing of the old mount.
Stop ==
    /\ kept' = FALSE
    /\ pc' = [r \in Requests |-> "none"]
    /\ looked' = [r \in Requests |-> None]
    /\ seen' = [r \in Requests |-> {}]
    /\ passed' = [r \in Requests |-> FALSE]
    /\ turned' = [r \in Requests |-> None]
    /\ cached' = [r \in Requests |-> FALSE]
    /\ mute' = [r \in Requests |-> FALSE]
    /\ owner' = [r \in Requests |-> None]
    /\ told' = [r \in Requests |-> FALSE]
    /\ ids' = disk
    /\ UNCHANGED <<kernel, disk, row, known>>

Next ==
    \/ Change \/ Stop
    \/ \E r \in Requests :
        \/ Look(r) \/ BeginBlind(r) \/ Follow(r) \/ FailToFollow(r)
        \/ Serve(r) \/ Read(r) \/ Record(r) \/ Reply(r)

Spec == Init /\ [][Next]_vars

AnswersAreCurrent ==
    \A r \in Requests :
        pc[r] = "reply" /\ ~mute[r] => owner[r] \in seen[r]

NoneIsKept == ~kept

\* No request and no value of the ids differs from another of its kind.
Symmetric == Permutations(Requests) \cup Permutations(Ids)

=============================================================================
