\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE hidden_names_order -------------------------
(***************************************************************************)
(* The order of changes of hidden names on an NFS source, for when several *)
(* requests run at once (rows F4184 and F4258). README.md, "The hidden     *)
(* names order model".                                                     *)
(*                                                                         *)
(* dcfs keeps a removed file that is open by a hidden name                 *)
(* (nfs_removal.tla, which has one request at a time and the rules for     *)
(* each). Here the requests that change such names overlap, each of its    *)
(* calls a step:                                                           *)
(*  - a RENAME over an open file: it takes the name from the file (notes   *)
(*    that in the one slot, HiddenFiles::unreturned_, then renames the     *)
(*    file to a hidden name), renames the other file onto it, and gives    *)
(*    the name back if that is refused (ReplaceAt). Where it cannot note   *)
(*    that, as the slot is full, it links the file to a hidden name first  *)
(*    (LinkToHidden), and removes that after a refusal;                    *)
(*  - the last RELEASE of a file. It looks whether the file has a name     *)
(*    left (the statx that Release gives EndFile), and if not removes its   *)
(*    hidden ones (RemoveHiddenNames). The kernel holds no lock for it;    *)
(*  - an RMDIR, which moves the hidden names out of the directory          *)
(*    (MoveHiddenTo);                                                      *)
(*  - a stat, which takes the link count from the server and then takes    *)
(*    off the hidden names that dcfs knows (SettleStat).                   *)
(* Each change first gives back a name that is still taken                 *)
(* (SettleTakenName): a RENAME that could not do so has left it. A RENAME  *)
(* does so only for a name in its own directories (SettleNamesIn).         *)
(*                                                                         *)
(* The rule. One order for the mount: a change holds it alone, a stat with *)
(* other stats. It begins before the request reads the slot, which hidden  *)
(* names a file has, or whether it has another, and ends once HiddenFiles  *)
(* has the server's answer. A RELEASE that finds another name holds it     *)
(* until the file counts as closed. The slot may be full at the end, so a  *)
(* RELEASE that has the order next settles that first.                     *)
(*                                                                         *)
(* Left out: crashes and the notes (nfs_removal.tla); a hide, a link or a  *)
(* removal that the server refuses, and the doubts after one; an UNLINK    *)
(* (HideAt), whose steps are the first of a RENAME's; the last FORGET,     *)
(* which removes the names of a file that was closed before it lost its    *)
(* own, by a RELEASE's steps; the directories' times, which a stat of a    *)
(* directory may put back; and what the kernel's locks of the directories  *)
(* keep apart (two RENAMEs onto one name, an RMDIR of a directory with     *)
(* other names).                                                           *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Renames,  \* the RENAMEs, each named after the name that it replaces
    AtOnce,   \* requests overlap; else one is served whole, as today
    Bugs      \* the rule left out (known_bugs/hidden_names_order_*), of:
              \*  "no_order": nothing is held
              \*  "after_reading": the order begins once the request has read
              \*    which names the file has
              \*  "after_look": a RELEASE looks for a name of the file before
              \*    the order begins
              \*  "not_settled": a request does not first give back a name that
              \*    one before it left taken
              \*  "stat_outside": a stat holds nothing

VARIABLES
    at,     \* at[r]: the file at the name r on the server, or None
    src,    \* the RENAMEs whose new file still has its old name
    has,    \* has[h]: the file with the hidden name h on the server, or None
    known,  \* known[h]: the same as HiddenFiles has it
    slot,   \* the name that is taken: [name, hidden], or NoSlot
    made,   \* how many hidden names were made
    open,   \* the files that a program has open
    ps,     \* each request: [pc, todo (hidden names), cur, rec (a slot),
            \* took (it has filled the slot)]
    told,   \* told[r]: what the RENAME was answered: "none", "ok", "failed"
    order,  \* who holds the order alone, or Nobody
    stat    \* the stat: [on, file, links, seen, wrong]; `seen`: how many
            \* names programs could see since it began

vars == <<at, src, has, known, slot, made, open, ps, told, order, stat>>

None == "none"
NoSlot == [name |-> None, hidden |-> 0]
Old(r) == <<"old", r>>
New(r) == <<"new", r>>
NoFile == <<None, None>>
Nobody == <<None, None>>
Gone == <<"gone", None>>  \* removed before, by its hidden name 1 alone
Files == {Old(r) : r \in Renames} \cup {New(r) : r \in Renames} \cup {Gone}
\* A file that may be closed has a RELEASE. The new ones stay open.
Release(f) == <<"release", f>>
Released == {Old(r) : r \in Renames} \cup {Gone}
Rename(r) == <<"rename", r>>
Rmdir == <<"rmdir", None>>
Procs == {Rename(r) : r \in Renames} \cup {Release(f) : f \in Released}
         \cup {Rmdir}
Hidden == 1..(Cardinality(Renames) + 2)
Idle == [pc |-> "idle", todo |-> {}, cur |-> 0, rec |-> NoSlot,
         took |-> FALSE]
Ended == {"idle", "over", "waits"}
NoStat == [on |-> FALSE, file |-> Gone, links |-> 0, seen |-> {},
           wrong |-> FALSE]

NoOrder == "no_order" \in Bugs
AfterReading == "after_reading" \in Bugs
AfterLook == NoOrder \/ "after_look" \in Bugs
StatOutside == NoOrder \/ "stat_outside" \in Bugs

Shown(f) == Cardinality({r \in Renames : at[r] = f})
            + Cardinality({r \in src : New(r) = f})
KnownOf(f) == {h \in Hidden : known[h] = f}
\* dcfs has the file open until its last RELEASE lets it go.
IsOpen(f) == f \in Released => ps[Release(f)].pc \in {"idle", "asked", "kept"}
Links(f) == Shown(f) + Cardinality({h \in Hidden : has[h] = f})

TypeOK ==
    /\ at \in [Renames -> Files \cup {NoFile}] /\ src \subseteq Renames
    /\ has \in [Hidden -> Files \cup {NoFile}]
    /\ known \in [Hidden -> Files \cup {NoFile}]
    /\ made \in Hidden /\ open \subseteq Files
    /\ told \in [Renames -> {"none", "ok", "failed"}]
    /\ \A p \in Procs :
         ps[p].pc \in {"idle", "asked", "begun", "settling", "go", "taken",
                       "linking", "named", "done", "refused", "returning",
                       "unlinking", "unlinked", "kept", "opened", "moving",
                       "moved", "over", "waits"}

Init ==
    /\ at = [r \in Renames |-> Old(r)] /\ src = Renames
    /\ has = [h \in Hidden |-> IF h = 1 THEN Gone ELSE NoFile]
    /\ known = has /\ slot = NoSlot /\ made = 1 /\ open = Files
    /\ ps = [p \in Procs |-> Idle] /\ told = [r \in Renames |-> "none"]
    /\ order = Nobody /\ stat = NoStat

Server == <<at, src, has>>
Others == <<open, made>>

To(p, pc) == ps' = [ps EXCEPT ![p].pc = pc]
\* The request ends, and the order with it.
End(p, pc) ==
    /\ To(p, pc) /\ order' = IF order = p THEN Nobody ELSE order
Answer(r, what) == told' = [told EXCEPT ![r] = what]
Goes(p, pc) == ps[p].pc = pc

(* The start of each request. *)
Ready(p) ==
    /\ Goes(p, "idle")
    /\ AtOnce \/ (~stat.on /\ \A q \in Procs : ps[q].pc \in Ended)
    /\ \A f \in Released : p = Release(f) => f \notin open
NamesOf(p) ==
    IF p = Rmdir THEN KnownOf(Gone)
    ELSE UNION {KnownOf(f) : f \in {g \in Released : p = Release(g)}}
\* A RELEASE that finds another name of its file removes no hidden one.
IsNamed(p) == \E f \in Released : p = Release(f) /\ Shown(f) > 0

Ask(p) ==
    /\ Ready(p)
    /\ ps' = [ps EXCEPT ![p].pc = IF AfterLook /\ IsNamed(p) THEN "kept"
                                                            ELSE "asked",
                        ![p].todo = IF AfterReading THEN NamesOf(p) ELSE {}]
    /\ UNCHANGED <<Server, known, slot, Others, told, order>>

Enter(p) ==
    /\ Goes(p, "asked")
    /\ NoOrder \/ (order = Nobody /\ (~stat.on \/ StatOutside))
    /\ order' = IF NoOrder THEN Nobody ELSE p
    /\ To(p, IF ~AfterLook /\ IsNamed(p) THEN "kept" ELSE "begun")
    /\ UNCHANGED <<Server, known, slot, Others, told>>

\* HoldUntilForget has waited, and the file is open no more.
LetGo(p) ==
    /\ Goes(p, "kept") /\ End(p, "over")
    /\ UNCHANGED <<Server, known, slot, Others, told>>

(* SettleTakenName, and ReturnName in it and after a refused RENAME.       *)
\* The look at the name: if a file is there, the slot ends. A RENAME may pass
\* it by: the name is in a directory that is not its own.
Settle(p) ==
    /\ Goes(p, "begun")
    /\ \/ /\ \/ slot = NoSlot \/ "not_settled" \in Bugs
             \/ \E r \in Renames : p = Rename(r)
          /\ To(p, "go") /\ UNCHANGED slot
       \/ /\ slot # NoSlot /\ "not_settled" \notin Bugs
          /\ IF at[slot.name] # NoFile THEN To(p, "go") /\ slot' = NoSlot
             ELSE /\ ps' = [ps EXCEPT ![p].pc = "settling", ![p].rec = slot]
                  /\ UNCHANGED slot
    /\ UNCHANGED <<Server, known, Others, told, order>>

\* The file's name is given back: a rename from the hidden one, over whatever
\* has the name by then.
GivenBack(rec) ==
    /\ has[rec.hidden] # NoFile
    /\ at' = [at EXCEPT ![rec.name] = has[rec.hidden]]
    /\ has' = [has EXCEPT ![rec.hidden] = NoFile]
    /\ known' = [known EXCEPT ![rec.hidden] = NoFile]
    /\ slot' = NoSlot /\ UNCHANGED src

\* A change that could not settle fails: a RELEASE leaves the names for later.
SettleBack(p) ==
    /\ Goes(p, "settling")
    /\ \/ GivenBack(ps[p].rec) /\ To(p, "go") /\ UNCHANGED <<told, order>>
       \/ /\ End(p, "waits")
          /\ told' = [r \in Renames |->
                        IF p = Rename(r) THEN "failed" ELSE told[r]]
          /\ UNCHANGED <<Server, known, slot>>
    /\ UNCHANGED Others

(* RENAME of New(r) onto r. *)
Take(r) ==
    LET p == Rename(r)
        h == made + 1
    IN
    /\ Goes(p, "go")
    /\ IF at[r] # NoFile /\ IsOpen(at[r])
       THEN /\ made' = h /\ known' = [known EXCEPT ![h] = at[r]]
            /\ IF slot = NoSlot
               THEN /\ slot' = [name |-> r, hidden |-> h]
                    /\ ps' = [ps EXCEPT ![p].pc = "taken", ![p].cur = h,
                                        ![p].took = TRUE]
               ELSE /\ ps' = [ps EXCEPT ![p].pc = "linking", ![p].cur = h]
                    /\ UNCHANGED slot
       ELSE To(p, "named") /\ UNCHANGED <<made, known, slot>>
    /\ UNCHANGED <<Server, open, told, order>>

Link(r) ==
    LET p == Rename(r) IN
    /\ Goes(p, "linking") /\ To(p, "named")
    /\ has' = [has EXCEPT ![ps[p].cur] = at[r]]
    /\ UNCHANGED <<at, src, known, slot, Others, told, order>>

Hide(r) ==
    LET p == Rename(r) IN
    /\ Goes(p, "taken") /\ To(p, "named")
    /\ has' = [has EXCEPT ![ps[p].cur] = at[r]]
    /\ at' = [at EXCEPT ![r] = NoFile]
    /\ UNCHANGED <<src, known, slot, Others, told, order>>

\* The server does it or not, and may have done it though it says no.
Move(r) ==
    LET p == Rename(r) IN
    /\ Goes(p, "named")
    /\ \/ /\ at' = [at EXCEPT ![r] = New(r)] /\ src' = src \ {r}
          /\ To(p, "done") \/ To(p, "refused")
       \/ UNCHANGED <<at, src>> /\ To(p, "refused")
    /\ UNCHANGED <<has, known, slot, Others, told, order>>

\* AfterTakenName. An empty slot fails its check.
Done(r) ==
    LET p == Rename(r) IN
    /\ Goes(p, "done") /\ End(p, "over")
    /\ slot' = IF ps[p].took THEN NoSlot ELSE slot
    /\ Answer(r, IF ps[p].took /\ slot = NoSlot THEN "failed" ELSE "ok")
    /\ UNCHANGED <<Server, known, Others>>

\* The same, or AfterRefusedRename for a file that was linked.
Refused(r) ==
    LET p == Rename(r) IN
    /\ Goes(p, "refused")
    /\ IF ~ps[p].took
       THEN /\ UNCHANGED slot
            /\ IF ps[p].cur # 0 /\ at[r] \notin {New(r), NoFile}
               THEN To(p, "unlinking") /\ UNCHANGED <<told, order>>
               ELSE /\ End(p, "over")
                    /\ Answer(r, IF at[r] = New(r) THEN "ok" ELSE "failed")
       ELSE IF slot = NoSlot
       THEN End(p, "over") /\ Answer(r, "failed") /\ UNCHANGED slot
       ELSE IF at[slot.name] # NoFile
       THEN End(p, "over") /\ Answer(r, "ok") /\ slot' = NoSlot
       ELSE /\ ps' = [ps EXCEPT ![p].pc = "returning", ![p].rec = slot]
            /\ UNCHANGED <<slot, told, order>>
    /\ UNCHANGED <<Server, known, Others>>

Return(r) ==
    LET p == Rename(r) IN
    /\ Goes(p, "returning") /\ End(p, "over") /\ Answer(r, "failed")
    /\ GivenBack(ps[p].rec) \/ UNCHANGED <<Server, known, slot>>
    /\ UNCHANGED Others

\* RemoveHiddenAt, after the refusal of a RENAME that had linked the file.
Unlinking(r) ==
    LET p == Rename(r) IN
    \/ /\ Goes(p, "unlinking") /\ To(p, "unlinked")
       /\ has' = [has EXCEPT ![ps[p].cur] = NoFile]
       /\ UNCHANGED <<at, src, known, slot, Others, told, order>>
    \/ /\ Goes(p, "unlinked") /\ End(p, "over") /\ Answer(r, "failed")
       /\ known' = [known EXCEPT ![ps[p].cur] = NoFile]
       /\ UNCHANGED <<Server, slot, Others>>

(* RELEASE of f. *)
Close(f) ==
    /\ f \in open /\ open' = open \ {f}
    /\ UNCHANGED <<Server, known, slot, made, ps, told, order>>

Unlink(f) ==
    LET p == Release(f)
        todo == IF AfterReading THEN ps[p].todo ELSE KnownOf(f)
    IN
    /\ Goes(p, "go")
    /\ IF todo = {} THEN End(p, "over") /\ UNCHANGED has
       ELSE \E h \in todo :
              /\ has' = [has EXCEPT ![h] = NoFile]
              /\ ps' = [ps EXCEPT ![p].pc = "unlinked", ![p].cur = h,
                                  ![p].todo = @ \ {h}]
              /\ UNCHANGED order
    /\ UNCHANGED <<at, src, known, slot, Others, told>>

Unlinked(f) ==
    LET p == Release(f) IN
    /\ Goes(p, "unlinked") /\ To(p, "go")
    /\ known' = [known EXCEPT ![ps[p].cur] = NoFile]
    /\ UNCHANGED <<Server, slot, Others, told, order>>

(* RMDIR of the directory with Gone's hidden name: MoveHiddenTo. *)
OpenHidden ==
    LET todo == IF AfterReading THEN ps[Rmdir].todo ELSE KnownOf(Gone) IN
    /\ Goes(Rmdir, "go")
    /\ IF \E h \in todo : has[h] # NoFile
       THEN /\ \E h \in todo :
                 /\ has[h] # NoFile
                 /\ ps' = [ps EXCEPT ![Rmdir].pc = "opened", ![Rmdir].cur = h]
            /\ UNCHANGED order
       ELSE End(Rmdir, "over")
    /\ UNCHANGED <<Server, known, slot, Others, told>>

NameMoved ==
    /\ Goes(Rmdir, "opened")
    /\ made' = made + 1 /\ known' = [known EXCEPT ![made + 1] = Gone]
    /\ ps' = [ps EXCEPT ![Rmdir].pc = "moving", ![Rmdir].todo = {made + 1}]
    /\ UNCHANGED <<Server, slot, open, told, order>>

\* ENOENT if the name has gone; the server may also refuse.
MoveHidden ==
    LET from == ps[Rmdir].cur
        to == CHOOSE h \in ps[Rmdir].todo : TRUE
    IN
    /\ Goes(Rmdir, "moving") /\ To(Rmdir, "moved")
    /\ \/ has' = [has EXCEPT ![to] = has[from], ![from] = NoFile]
       \/ UNCHANGED has
    /\ UNCHANGED <<at, src, known, slot, Others, told, order>>

\* If the old name is there the move was not done. If not, it was: the client
\* sent the call twice.
Moved ==
    LET from == ps[Rmdir].cur
        to == CHOOSE h \in ps[Rmdir].todo : TRUE
    IN
    /\ Goes(Rmdir, "moved") /\ End(Rmdir, "over")
    /\ known' = [known EXCEPT ![IF has[from] # NoFile THEN to ELSE from]
                                = NoFile]
    /\ UNCHANGED <<Server, slot, Others, told>>

(* The stat. *)
StatBegins(f) ==
    /\ ~stat.on /\ ~stat.wrong
    /\ StatOutside \/ order = Nobody
    /\ AtOnce \/ \A p \in Procs : ps[p].pc \in Ended
    /\ stat' = [on |-> TRUE, file |-> f, links |-> Links(f),
                seen |-> {Shown(f)}, wrong |-> FALSE]

StatEnds ==
    /\ stat.on
    /\ stat' = [NoStat EXCEPT
         !.wrong = stat.links \notin
                     {n + Cardinality(KnownOf(stat.file)) : n \in stat.seen}]

Change ==
    \/ \E p \in Procs : Ask(p) \/ Enter(p) \/ LetGo(p) \/ Settle(p)
                       \/ SettleBack(p)
    \/ \E r \in Renames : \/ Take(r) \/ Link(r) \/ Hide(r) \/ Move(r)
                          \/ Done(r) \/ Refused(r) \/ Return(r)
                          \/ Unlinking(r)
    \/ \E f \in Released : Close(f) \/ Unlink(f) \/ Unlinked(f)
    \/ OpenHidden \/ NameMoved \/ MoveHidden \/ Moved

Next ==
    \/ /\ Change
       /\ stat' = IF stat.on
                  THEN [stat EXCEPT !.seen =
                          @ \cup {Shown(f)' : f \in {stat.file}}]
                  ELSE stat
    \/ /\ (\E f \in Files : StatBegins(f)) \/ StatEnds
       /\ UNCHANGED <<Server, known, slot, Others, ps, told, order>>

Spec == Init /\ [][Next]_vars

Quiet == \A p \in Procs : ps[p].pc \in Ended

\* No file is lost: what is renamed has one of its names all the time, and a
\* file that a program has open is on the server.
NewKept == \A r \in Renames : r \in src \/ at[r] = New(r)
OpenKept == \A f \in open : Links(f) > 0
\* A RENAME is answered what became of it.
TrueAnswers ==
    \A r \in Renames : /\ told[r] = "ok" => at[r] = New(r)
                       /\ told[r] = "failed" => r \in src
\* A name that was replaced leads somewhere again, or will: the slot has it,
\* and its file is there.
NameThere ==
    Quiet => \A r \in Renames :
               at[r] # NoFile \/ (slot.name = r /\ has[slot.hidden] # NoFile)
\* dcfs knows the hidden names that there are, and a file whose last RELEASE
\* could remove them has none.
NamesKnown == Quiet => known = has
NoneLeft ==
    Quiet => \A f \in Released :
               ps[Release(f)].pc = "over" => KnownOf(f) = {}
\* A stat tells how many names programs could see at some time while it ran.
StatTrue == ~stat.wrong
\* A request that holds the order alone stats too (KeepTime, RenameName), and
\* must not wait for itself: it is told the truth with no order of its own.
HolderStatTrue ==
    \A p \in Procs :
      order = p /\ ps[p].pc \in {"begun", "settling", "go", "named"}
      => \A f \in Files : Links(f) = Shown(f) + Cardinality(KnownOf(f))

\* Reached (each expected to be violated): a name left taken by one RENAME and
\* given back by another request; a hidden name that moved and was removed.
NoSettledReached ==
    \A p \in Procs : Goes(p, "go") => ps[p].rec = NoSlot
\* A file that was linked as the slot was full, and is not replaced.
NoLinkedRefusedReached == \A r \in Renames : ~Goes(Rename(r), "unlinking")
NoMovedRemovedReached ==
    ~(Goes(Release(Gone), "unlinked") /\ ps[Release(Gone)].cur # 1)
=============================================================================
