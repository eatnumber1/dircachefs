\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------- MODULE listing -------------------------------
(***************************************************************************)
(* A directory listed in parts (F3068; README.md, "The listing model").    *)
(* One directory D. A fill reads its names and records what they are a     *)
(* part at a time; it may end after any part, and a later one goes on.     *)
(* Meanwhile a reader lists D from offset to offset, and names of D are    *)
(* made, removed and renamed.                                              *)
(*                                                                         *)
(* An offset is a row's number (SQLite's rowid of its dentry): a reader    *)
(* gets the known rows after its offset, in the order of their numbers. A  *)
(* new row's number is the highest there is plus one (sqlite3.c's          *)
(* OP_NewRowid, for a table with no AUTOINCREMENT), so the number of the   *)
(* highest row, once that is deleted, is given again.                      *)
(*                                                                         *)
(* What is claimed (the properties below): a name that is there from the   *)
(* reader's start to its end is given exactly once; one that was there at  *)
(* no time in between is never given; and the reader comes to its end      *)
(* however many fills end early, if the place of a reading that waits is   *)
(* not lost for ever again.                                                *)
(*                                                                         *)
(* A fill reads D's names a part at a time too, and a request that ends    *)
(* between two parts leaves the reading waiting where it is, in the memory *)
(* of the daemon (F3120); the next fill goes on with it. A name made       *)
(* meanwhile may be met or not, as one open directory gives it. Names may  *)
(* be probed and recorded before the last is read (as on NFS), but D is    *)
(* not complete until then.                                                *)
(*                                                                         *)
(* What a fill that ended leaves for the next: the names it has not probed *)
(* are listed rows, which say that they are there and not what they are,   *)
(* and the listing is complete. A reader that is given the names alone     *)
(* gets those as they are; for one that is given the attributes with them  *)
(* (Plus) each is probed first, and an unknown row is probed for both.     *)
(*                                                                         *)
(* A read of the backing filesystem may fail too (a disk with an error,    *)
(* F3126). A probe's ends the fill in the same way. The reader whose       *)
(* request it was needs no fill from then on: D is read once for it, names *)
(* alone, and it is given those, known or not, as the backing filesystem   *)
(* gives them. If that reading fails too, the reader gets the names before *)
(* the error, and then the error in place of the end. A row that the reader  *)
(* would pass, for a name of the reading behind it, gets a new, higher     *)
(* number: nfsd opens D again for each part, and so may go on with the     *)
(* rows and no word of the error (listing_reopen.tla; F3253).              *)
(*                                                                         *)
(* On such a disk a name may also be gone while its row says it is there:  *)
(* the power failed before the disk had the name, and the start after it   *)
(* could not read D. A reader may be given that one from the rows, but not *)
(* once D was read for it.                                                 *)
(*                                                                         *)
(* Finer than the code, which records an ended fill in one commit: here    *)
(* each probed name is one, and a reader may read in between. The rows of  *)
(* other directories are left out: with one above D's, a new number is     *)
(* higher still, and the number of D's highest row is not given again.     *)
(*                                                                         *)
(* Left out, and in dcfs.tla: the phases of a change, the objects and the  *)
(* attributes. Of a crash there is what a start forgets (Recover): it ends *)
(* the readers of its own mount, but an NFS client's goes on over it. Not  *)
(* that a power loss may take the last commits, and the numbers in them.   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Names,       \* the names that may be in D
    MaxNum,      \* bound on a row's number
    MaxChanges,  \* bound on makes, removals and renames
    MaxForgets,  \* bound on ForgetAbsent, Recover and Lose
    MaxGiven,    \* most names one reply gives
    ReadsFail,   \* whether the backing filesystem's reads may fail
    Plus,        \* whether the reader is given the attributes with the names
                 \* and so needs each name's object (a readdirplus)
    Bugs         \* the rules left out (known_bugs/listing_*), of:
                 \*  "passes_unknown": a listing goes on past an unknown row
                 \*  "ends_early": it says "end" though names are unrecorded
                 \*  "forget_deletes": ForgetAbsent deletes rows (the code
                 \*    before)
                 \*  "recover_deletes": so does Recover (the code before)
                 \*  "prunes_unlisted": the completion prunes the row of
                 \*    every name it did not read, one made since too
                 \*  "loses_place": a reading of the names that waits begins
                 \*    again (the code before)
                 \*  "reads_none": a request may end before it has brought the
                 \*    reading on
                 \*  "part_is_whole": a fill that ends early completes the listing
                 \*    with names not read
                 \*  "drops_all": a fill that ends early records nothing (the
                 \*    code before): what it recorded is taken back
                 \*  "ends_at_once": a fill may end before its first probe
                 \*  "renumbers": a row written again gets a new number
                 \*    (INSERT OR REPLACE)
                 \*  "gives_unknown": a listing gives unknown rows too,
                 \*    whether or not the name is there
                 \*  "probes_on": a reader whose request met a failed probe
                 \*    waits for the next one
                 \*  "cut_is_end": the end of a reading that failed is given
                 \*    as D's
                 \*  "alone_gives_known": a reader with a reading of its own
                 \*    is given every known row, in the reading or not
                 \*  "passed_over_stay": the rows that a reader with a cut
                 \*    reading passes keep their numbers (the code before)
                 \*  "in_use_misses": a reading that a request uses is not told
                 \*    of a change of names (the code before)
                 \*  "others_go_on": a completed listing leaves the other
                 \*    readings of D (listing_two.tla)
                 \*  "asked_is_known": a request looks for no unknown row before
                 \*    the last that it probed (the code before;
                 \*    listing_two.tla)

VARIABLES
    there,     \* the names in D, on the backing filesystem
    num,       \* each name's row: its number, 0 for no row
    st,        \* and its state ("known": present, with its object; "listed":
               \* it is there, and nobody has probed it)
    complete,  \* children_complete: a name with no row is absent
    lost,      \* the names that a power loss took and whose rows are known
    fill,      \* "none", "on": a request is at it, or "waits": its reading of
               \* the names has not come to their end
    listed,    \* the names it read, and those that changed since it began
    ahead,     \* the names it has yet to read
    mine,      \* the names this request's fill recorded, if it read none (for
               \* fewer states: only then does a rule ask)
    got,       \* whether this request's fill read a name, until the last is
    reader,    \* "none", "on", "end", or "error"
    off,       \* its offset: the number of the last row it was given
    alone,     \* "no", or since a read for it failed how the reading of D
               \* for it alone went: "whole", or "cut" by an error
    seen,      \* the names of that reading
    given,     \* how often it was given each name (2: twice or more)
    always,    \* the names there all the time since it started
    ever,      \* the names there at any time since, or lost and not yet known
               \* to be, by a reading for it
    changes, forgets

rowv == <<num, st, complete, lost>>
fillv == <<fill, listed, ahead, mine, got>>
readv == <<reader, off, alone, seen, given, always, ever>>
vars == <<there, rowv, fillv, readv, changes, forgets>>

States == {"none", "known", "listed", "absent", "unknown"}

ASSUME /\ Names # {} /\ IsFiniteSet(Names)
       /\ {MaxNum, MaxChanges, MaxForgets, MaxGiven} \subseteq Nat
       /\ MaxNum >= Cardinality(Names) /\ MaxGiven >= 1
       /\ {ReadsFail, Plus} \subseteq BOOLEAN

\* The names whose row in rows r (Put) has state s.
In(r, s) == {n \in Names : r[2][n] = s}
\* Those whose row says that they are there.
Present(r) == In(r, "known") \cup In(r, "listed")
\* Those that must be probed before the reader is given them, or what is behind.
Unprobed(r) == In(r, "unknown") \cup IF Plus THEN In(r, "listed") ELSE {}

TypeOK ==
    /\ there \subseteq Names
    /\ num \in [Names -> 0..MaxNum] /\ st \in [Names -> States]
    /\ \A n \in Names : num[n] = 0 <=> st[n] = "none"
    /\ \A n, m \in Names : num[n] = num[m] /\ num[n] # 0 => n = m
    /\ complete \in BOOLEAN /\ lost \subseteq Present(<<num, st>>)
    /\ fill \in {"none", "on", "waits"} /\ got \in BOOLEAN
    /\ listed \subseteq Names /\ mine \subseteq Names /\ ahead \subseteq there
    /\ fill = "none" => listed = {} /\ ahead = {}
    /\ complete => ahead = {} /\ fill # "waits"
    /\ reader \in {"none", "on", "end", "error"} /\ off \in 0..MaxNum
    /\ alone \in {"no", "whole", "cut"} /\ seen \subseteq Names
    /\ given \in [Names -> 0..2]
    /\ always \subseteq ever /\ ever \subseteq Names
    /\ changes \in 0..MaxChanges /\ forgets \in 0..MaxForgets

Highest(s) == CHOOSE x \in s \cup {0} : \A y \in s : y <= x

\* Row n written with state s in rows <<numbers, states>>: in place, or as a
\* new one with the next number (kSqlPutDentry's ON CONFLICT DO UPDATE keeps
\* the rowid).
Put(r, n, s) ==
    <<[r[1] EXCEPT ![n] =
         IF @ = 0 \/ "renumbers" \in Bugs
         THEN Highest({r[1][m] : m \in Names \ {n}}) + 1 ELSE @],
      [r[2] EXCEPT ![n] = s]>>
\* The rows become r, if their numbers are within the bound; the names in made
\* are there now.
RowsWith(r, made) ==
    /\ \A n \in Names : r[1][n] <= MaxNum
    /\ num' = r[1] /\ st' = r[2]
    /\ lost' = (lost \ made) \cap Present(r)
Rows(r) == RowsWith(r, {})
Now == <<num, st>>
\* The rows of the names in s deleted.
Without(r, s) ==
    <<[n \in Names |-> IF n \in s THEN 0 ELSE r[1][n]],
      [n \in Names |-> IF n \in s THEN "none" ELSE r[2][n]]>>

Listable == complete /\ Unprobed(Now) = {}

\* D as the first request finds it: never listed. (That a listed directory
\* holds what is there is reached, not assumed.)
Init ==
    /\ there \in SUBSET Names
    /\ num = [n \in Names |-> 0] /\ st = [n \in Names |-> "none"]
    /\ complete = FALSE /\ lost = {}
    /\ fill = "none" /\ listed = {} /\ ahead = {} /\ mine = {} /\ got = FALSE
    /\ reader = "none" /\ off = 0 /\ alone = "no" /\ seen = {}
    /\ given = [n \in Names |-> 0]
    /\ always = {} /\ ever = {} /\ changes = 0 /\ forgets = 0

-----------------------------------------------------------------------------
(* The fill. *)

NoFill == fill' = "none" /\ listed' = {} /\ ahead' = {} /\ mine' = {}
          /\ got' = FALSE

\* A request needs what is not recorded: the names are read, from the start or
\* from where the last request left off. With the listing complete, only
\* unknown rows are left to probe, and no name is read.
FillStarts ==
    /\ ~Listable /\ fill # "on"
    /\ fill' = "on" /\ mine' = {} /\ got' = FALSE
    /\ IF fill = "waits" THEN UNCHANGED <<listed, ahead>>
       ELSE listed' = {} /\ ahead' = IF complete THEN {} ELSE there
    /\ UNCHANGED <<there, readv, changes, forgets>>
FillStart == FillStarts /\ UNCHANGED rowv

\* A name read. (A part has more: that is this, with nothing in between.) Which
\* is next is fixed, for fewer states: with the names exchanged, one order is
\* like another.
FillReads ==
    /\ fill = "on" /\ ahead # {}
    /\ LET n == CHOOSE m \in ahead : TRUE
       IN /\ listed' = listed \cup {n} /\ ahead' = ahead \ {n}
          /\ got' = (ahead # {n})
    /\ UNCHANGED <<there, rowv, fill, mine, readv, changes, forgets>>

\* The request ends between two parts, and the reading waits. It has read one
\* first, so that each request brings it on.
ReadingWaits ==
    /\ fill = "on" /\ ahead # {} /\ (got \/ "reads_none" \in Bugs)
    /\ IF "loses_place" \in Bugs THEN NoFill
       ELSE /\ fill' = "waits" /\ mine' = {} /\ got' = FALSE
            /\ UNCHANGED <<listed, ahead>>
    /\ UNCHANGED <<there, rowv, readv, changes, forgets>>

\* A reading that waits is dropped: for the memory it takes, or because the
\* kernel forgot D.
ReadingLost ==
    /\ fill = "waits" /\ NoFill
    /\ UNCHANGED <<there, rowv, readv, changes, forgets>>

\* The names to be probed: the rows that the reader waits for, before the read
\* names with no row, which one that is given the names alone does not need. (A
\* read name with a row needs none: whoever changed it since wrote that.)
ToProbe ==
    IF Unprobed(Now) # {} THEN Unprobed(Now)
    ELSE IF Plus THEN listed \cap In(Now, "none") ELSE {}

\* One name probed and recorded.
FillPart ==
    /\ fill = "on"
    /\ \E n \in ToProbe :
         /\ Rows(Put(Now, n, IF n \in there THEN "known" ELSE "absent"))
         /\ mine' = IF complete \/ "drops_all" \in Bugs THEN mine \cup {n}
                    ELSE {}
    /\ UNCHANGED <<there, complete, fill, listed, ahead, got, readv, changes,
                   forgets>>

\* The rows the completion deletes, of r: those of absent names, which "no
\* row" says from here on, and of names that were not read, unless they changed
\* since the reading began (Changed): a lost one's, or one's that an earlier
\* fill recorded.
Pruned(r) == In(r, "absent") \cup (Names \ listed)

\* The rows r with those of the names in s, in any order, in the state `state`.
RECURSIVE PutAll(_, _, _)
PutAll(r, s, state) ==
    IF s = {} THEN {r}
    ELSE UNION {PutAll(Put(r, n, state), s \ {n}, state) : n \in s}
\* "drops_all": the rows as if the fill had recorded none.
TakenBack ==
    IF complete
    THEN <<num, [n \in Names |-> IF n \in mine THEN "unknown" ELSE st[n]]>>
    ELSE Without(Now, mine)
\* The rows once a fill that ends has recorded what it leaves.
Recorded ==
    {IF complete THEN r ELSE Without(r, Pruned(r)) :
        r \in PutAll(Now, listed \cap In(Now, "none"), "listed")}
CutRows == IF "drops_all" \in Bugs THEN {TakenBack} ELSE Recorded

\* No name is left to probe: the commit that completes the listing.
FillCompletes ==
    /\ fill = "on" /\ ahead = {} /\ ToProbe = {}
    /\ \E r \in Recorded : Rows(r)
    /\ complete' = TRUE /\ NoFill
    /\ UNCHANGED <<there, readv, changes, forgets>>

\* A fill that ends early: the read names with no row become listed ones, and
\* the listing is complete. With nothing read it has recorded a name first, so
\* that each request brings the listing on.
FillEnds ==
    /\ fill = "on" /\ (ahead = {} \/ "part_is_whole" \in Bugs)
    /\ mine # {} \/ ~complete \/ "ends_at_once" \in Bugs
    /\ \E r \in CutRows : Rows(r)
    /\ complete' = (complete \/ "drops_all" \notin Bugs) /\ NoFill
    /\ UNCHANGED <<there, readv, changes, forgets>>

\* The rows r with those of the names in s after every other, in any order.
RECURSIVE MoveAll(_, _)
MoveAll(r, s) ==
    IF s = {} THEN {r}
    ELSE UNION {MoveAll(<<[r[1] EXCEPT ![n] =
                             Highest({r[1][m] : m \in Names}) + 1], r[2]>>,
                        s \ {n}) : n \in s}

\* D read for the reader alone, with the rows r: a name that has none gets an
\* unknown one, for its number. (That says nothing false of the others.) A
\* lost name is not among them, and is not given from here on.
ReadAlone(r) ==
    /\ ever' = {n \in ever : n \notin lost \/ given[n] > 0}
    /\ \E s \in SUBSET there :
        /\ seen' = s
        /\ alone' \in IF s = there THEN {"whole", "cut"} ELSE {"cut"}
        /\ \E w \in PutAll(r, s \cap In(r, "none"), "unknown") :
             LET passed == {n \in Names \ s :
                              /\ w[1][n] > off
                              /\ \E m \in s : w[1][m] > w[1][n]}
             IN \E m \in MoveAll(w, IF alone' = "whole" \/
                                       "passed_over_stay" \in Bugs
                                    THEN {} ELSE passed) : Rows(m)
Needs == reader = "on" /\ alone = "no" /\ "probes_on" \notin Bugs

\* A probe fails, maybe the fill's first one. The fill was for the reader if
\* there is one that needs it.
FillFails ==
    /\ ReadsFail /\ fill = "on" /\ ahead = {} /\ ToProbe # {}
    /\ \E r \in CutRows :
         IF Needs THEN ReadAlone(r)
         ELSE Rows(r) /\ UNCHANGED <<alone, seen, ever>>
    /\ complete' = (complete \/ "drops_all" \notin Bugs) /\ NoFill
    /\ UNCHANGED <<there, reader, off, given, always, changes, forgets>>

\* Another read for the reader fails: of D's names, which leaves nothing for a
\* fill to record, or of the attributes that go with a name. It stands also for a
\* listing of a directory that a killed run was changing on NFS (row F3155,
\* DirCacheFS::NamesOfLate): each open directory has a reading of its own there
\* though none failed, so this step must not come to depend on a failure.
ReadFails ==
    /\ ReadsFail /\ Needs /\ ReadAlone(Now)
    /\ UNCHANGED complete /\ (NoFill \/ UNCHANGED fillv)
    /\ UNCHANGED <<there, reader, off, given, always, changes, forgets>>

-----------------------------------------------------------------------------
(* What happens to D meanwhile. *)

\* The name n made (now) or removed; its row says so, or, if the change's
\* phase 3 could not record it, is unknown, as phase 1 left it.
Said(n, now) == {IF now THEN "known" ELSE "absent", "unknown"}
\* What a reading has yet to read, of `left`, once D's names are s: it may meet
\* a name made since or not.
Left(left, s) ==
    {(left \cap s) \cup new : new \in IF left = {} THEN {{}} ELSE {{}, s \ there}}
\* D's names become s, by a change of names.
Changed(s, names) ==
    /\ changes < MaxChanges /\ changes' = changes + 1
    /\ there' = s
    /\ always' = always \cap s
    /\ ever' = IF reader = "on" THEN ever \cup s ELSE ever
    \* With a fill at its probes: the code's guard drops it (CanFill). It need
    \* not, for these properties: the change wrote its name's row. A reading of
    \* the names goes on: it may meet a name made since, and no row that a
    \* change wrote is pruned at its end.
    /\ \/ /\ UNCHANGED <<fill, mine, got>>
          /\ "in_use_misses" \in Bugs => fill # "on"
          /\ listed' = IF fill = "none" \/ complete \/ "prunes_unlisted" \in Bugs
                       THEN listed ELSE listed \cup names
          /\ ahead' \in Left(ahead, s)
       \* The guard keeps this request from recording what it read, and the
       \* reading waits for the next, which nothing keeps from it.
       \/ /\ "in_use_misses" \in Bugs /\ fill = "on" /\ ahead # {}
          /\ fill' = "waits" /\ mine' = {} /\ got' = FALSE /\ UNCHANGED listed
          /\ ahead' \in Left(ahead, s) \ {{}}
       \/ fill = "on" /\ ahead = {} /\ NoFill
    /\ UNCHANGED <<complete, reader, off, alone, seen, given, forgets>>

Make(n) ==
    /\ n \notin there /\ Changed(there \cup {n}, {n})
    /\ \E s \in Said(n, TRUE) : RowsWith(Put(Now, n, s), {n})
Remove(n) ==
    /\ n \in there /\ Changed(there \ {n}, {n})
    /\ \E s \in Said(n, FALSE) : Rows(Put(Now, n, s))
\* n renamed to m, which it replaces if that is there.
Rename(n, m) ==
    /\ n \in there /\ m # n /\ Changed((there \ {n}) \cup {m}, {n, m})
    /\ \E s \in Said(n, FALSE), t \in Said(m, TRUE) :
         RowsWith(Put(Put(Now, n, s), m, t), {m})

\* D found changed behind dcfs's back (cache::ForgetNegativeDentries): what is
\* said to be absent is unknown from here on, and the listing incomplete.
\* Whether anything did change is no matter: any time will do.
ForgetAbsent ==
    /\ forgets < MaxForgets /\ forgets' = forgets + 1
    /\ IF "forget_deletes" \in Bugs THEN Rows(Without(Now, In(Now, "absent")))
       ELSE /\ st' = [n \in Names |-> IF st[n] = "absent" THEN "unknown"
                                      ELSE st[n]]
            /\ UNCHANGED <<num, lost>>
    /\ complete' = FALSE
    \* The epoch moved: a fill that read its names before is dropped.
    /\ NoFill
    /\ UNCHANGED <<there, readv, changes>>

\* A start after a crash that left D changed (cache::RecoverDirty): nothing
\* that was recorded of it is believed. (A change that the crash cut off is
\* Changed, with its names unknown.) What dcfs kept with an open directory, a
\* reading for the reader alone, is gone.
Recover ==
    /\ forgets < MaxForgets /\ forgets' = forgets + 1
    /\ IF "recover_deletes" \in Bugs THEN Rows(Without(Now, Names))
       ELSE /\ st' = [n \in Names |-> IF st[n] = "none" THEN "none"
                                      ELSE "unknown"]
            /\ lost' = {} /\ UNCHANGED num
    /\ complete' = FALSE
    /\ NoFill
    /\ alone' = "no" /\ seen' = {}
    /\ UNCHANGED <<there, reader, off, given, always, ever, changes>>

\* The power fails before the disk has n, and the start after it cannot read D,
\* so n's row stays. (It ends the readers: there is none yet.) Bounded with
\* ForgetAbsent, for fewer states.
Lose(n) ==
    /\ ReadsFail /\ reader = "none" /\ fill = "none"
    /\ n \in there /\ n \in Present(Now)
    /\ forgets < MaxForgets /\ forgets' = forgets + 1
    /\ there' = there \ {n} /\ lost' = lost \cup {n}
    /\ UNCHANGED <<num, st, complete, fillv, readv, changes>>
\* A lost name is used, and found gone.
LossFound(n) ==
    /\ n \in lost /\ Rows(Put(Now, n, "unknown"))
    /\ UNCHANGED <<there, complete, fillv, readv, changes, forgets>>

-----------------------------------------------------------------------------
(* The reader. *)

ReadStart ==
    /\ reader = "none" /\ reader' = "on"
    /\ always' = there /\ ever' = there \cup lost
    /\ UNCHANGED <<there, rowv, fillv, off, alone, seen, given, changes,
                   forgets>>

\* The rows a reply may give: the known ones after the offset and below the
\* lowest unknown one after it. To a reader with a reading of its own, the
\* known and the unknown ones that this has, and none is waited for. (Nor is one
\* of `past`, which only listing_two.tla has.)
LimitPast(past) ==
    LET after == {num[n] : n \in {m \in Unprobed(Now) \ past : num[m] > off}}
    IN IF \/ after = {} \/ alone # "no"
          \/ Bugs \cap {"passes_unknown", "gives_unknown"} # {}
       THEN MaxNum + 1
       ELSE CHOOSE x \in after : \A y \in after : x <= y
Listed ==
    IF alone # "no"
    THEN ((Present(Now) \cup In(Now, "unknown")) \cap seen)
           \cup IF "alone_gives_known" \in Bugs THEN Present(Now) ELSE {}
    ELSE (Present(Now) \ Unprobed(Now))
           \cup IF "gives_unknown" \in Bugs THEN In(Now, "unknown") ELSE {}
ReadyPast(past) == {n \in Listed : num[n] > off /\ num[n] < LimitPast(past)}

\* One reply with names: the first of Ready, up to MaxGiven.
ReadSomePast(past) ==
    /\ reader = "on" /\ ReadyPast(past) # {}
    /\ \E k \in 1..MaxGiven :
         /\ k <= Cardinality(ReadyPast(past))
         /\ LET ready == ReadyPast(past)
                part == {n \in ready :
                          Cardinality({m \in ready : num[m] < num[n]}) < k}
            IN /\ given' = [n \in Names |->
                              IF n \in part /\ given[n] < 2 THEN given[n] + 1
                              ELSE given[n]]
               /\ off' = Highest({num[n] : n \in part})
    /\ UNCHANGED <<there, rowv, fillv, reader, alone, seen, always, ever,
                   changes, forgets>>

\* The empty reply: the listing is complete, and nothing after the offset is
\* undecided. With neither, the request goes on filling. After a reading for
\* the reader alone, it is the end of that, or its error.
ReadEndPast(past) ==
    /\ reader = "on" /\ ReadyPast(past) = {}
    /\ LimitPast(past) = MaxNum + 1
    /\ complete \/ alone # "no" \/ "ends_early" \in Bugs
    /\ reader' = IF alone = "cut" /\ "cut_is_end" \notin Bugs THEN "error"
                 ELSE "end"
    /\ UNCHANGED <<there, rowv, fillv, off, alone, seen, given, always, ever,
                   changes, forgets>>

ReadSome == ReadSomePast({})
ReadEnd == ReadEndPast({})

-----------------------------------------------------------------------------
Next ==
    \/ FillStart \/ FillReads \/ ReadingWaits \/ ReadingLost
    \/ FillPart \/ FillCompletes \/ FillEnds
    \/ FillFails \/ ReadFails
    \/ \E n \in Names : Make(n) \/ Remove(n)
    \/ \E n, m \in Names : Rename(n, m)
    \/ ForgetAbsent \/ Recover
    \/ \E n \in Names : Lose(n) \/ LossFound(n)
    \/ ReadStart \/ ReadSome \/ ReadEnd

\* What a request does comes about; an early end or a change need not.
\* A probe is answered, maybe with an error, and maybe each one is.
Fair == /\ WF_vars(FillStart) /\ WF_vars(FillReads)
        /\ WF_vars(FillPart \/ FillFails)
        /\ WF_vars(FillCompletes)
        /\ WF_vars(ReadSome) /\ WF_vars(ReadEnd)
Spec == Init /\ [][Next]_vars /\ Fair

-----------------------------------------------------------------------------
(* Properties. *)

\* A name there all the time is given at most once, and by the end once.
GivenOnce == \A n \in always : given[n] <= 1
GivenByTheEnd == reader = "end" => \A n \in always : given[n] = 1
\* A name there at no time since the start is not given: one removed before
\* it, say. (A renamed one may be given under both its names, or neither.) Nor
\* a lost one, once D was read for the reader alone.
NoneThatNeverWas == \A n \in Names : given[n] > 0 => n \in ever
\* The rows are true of D: a known or a listed row's name is there, or lost, an
\* absent one's is not, and with the listing complete neither is a name with no
\* row.
RowsTrue ==
    /\ Present(Now) = (Present(Now) \cap there) \cup lost
    /\ lost \cap there = {} /\ In(Now, "absent") \cap there = {}
    /\ complete => In(Now, "none") \cap there = {}
\* The reader comes to its end, or to the error of the backing filesystem's own
\* listing.
ReaderEnds == (reader = "on") ~> (reader \in {"end", "error"})
\* Assumed: there is a last reading that is dropped as it waits. (Not a last
\* early end: however many fills end early or fail.)
ReadingsAreKept == <>[][~ReadingLost]_vars
ReadingEnds == ReadingsAreKept => ReaderEnds

\* Reached (MC_listing_reach_*.cfg): a reader amid a directory whose fill
\* ended early, one given a name that no probe has reached, and one that got a
\* renamed file under both its names.
NoFillEndedReached ==
    ~(reader = "on" /\ off > 0 /\ complete /\ Unprobed(Now) # {}
        /\ changes = 0 /\ forgets = 0)
NoUnprobedGivenReached ==
    ~(\E n \in Names : given[n] = 1 /\ st[n] = "unknown" /\ mine = {}
        /\ changes = 0 /\ forgets = 0)
NoRenamedTwiceReached ==
    ~(\E n, m \in Names : n # m /\ reader = "end" /\ given[n] = 1
        /\ given[m] = 1 /\ n \notin there /\ m \notin always /\ changes = 1)
=============================================================================
