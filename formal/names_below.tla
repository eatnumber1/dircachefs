\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE names_below ----------------------------
(***************************************************************************)
(* What dcfs caches while mountpoints= has names (row F3078): what is      *)
(* below such a name changes natively, with no request to dcfs, and is     *)
(* reached all the same by an NFS client's handle, or by another link of a *)
(* file. README.md, "The names below model".                               *)
(*                                                                         *)
(* An object is known to be outside once a read of it has shown so: of a   *)
(* directory, that its ".." leads to the root past the names; of a file,   *)
(* that the cache has as many names of it as it has links, for a name is   *)
(* recorded only in a directory known to be outside. It stays known,       *)
(* whatever names the cache loses, until dcfs links or renames the file    *)
(* into or out of a directory that is not known to be outside, or until    *)
(* rule B. Nothing else brings it below: a native link or rename from      *)
(* outside changes what is outside, and no native program may do that      *)
(* while dcfs has the cache. (In the database: inodes.nlink, NULL if it is *)
(* not known.)                                                             *)
(*                                                                         *)
(* The rules:                                                              *)
(*  A. While names are set, a row has facts only if its object is known to *)
(*     be outside, and a name, present or absent, or a listing, is served  *)
(*     only if its directory is. Anything else is read from the backing at *)
(*     each request, and the kernel gets it with a timeout of 0. A name is *)
(*     recorded only if its directory is known to be outside: dcfs asks    *)
(*     the backing first where it is not. The kernel gets the name of a    *)
(*     file with a timeout of 0 wherever it is: a RENAME takes the timeout *)
(*     along.                                                              *)
(*  B. A start with a name that the last had not looks at the names that   *)
(*     the cache has. What they do not show to be outside the last names   *)
(*     and the new is not known to be so any more: it loses its facts, and *)
(*     a directory the names in it, in one durable transaction before      *)
(*     anything is read. No row goes, and no mark. A start that recovers   *)
(*     marked objects does so too, if either had names, and goes by none   *)
(*     of these objects' own names: a power loss may have undone the move  *)
(*     that took one outside, with all that is in it.                      *)
(*  C. While names are set, and until the next boot once one was taken out, *)
(*     the record that first shows an object to be outside comes with a    *)
(*     dirty mark, in one transaction: what it says may be a native change *)
(*     of a moment ago. (Later ones need none: nobody but dcfs brings it   *)
(*     below again.)                                                       *)
(*                                                                         *)
(* A name that is a btrfs subvolume needs none of them: no link crosses    *)
(* it, and dcfs has no row below it. It is not in the database's list.     *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - Two names, "A" and "B", and one directory, A's. One file f, with a   *)
(*    place for a link outside ("y") and one or two in A. A number stands  *)
(*    for all else that can change of each (attributes, xattrs, a          *)
(*    listing). (B is there for what a second name does to A's.)           *)
(*  - A request is one step, dcfs's own changes too, but for the LINK and  *)
(*    RENAME of f: phase 1's mark is durable, and phase 3 records what it  *)
(*    read, or could not.                                                  *)
(*  - A sync point makes durable what the scheme proves of the marked      *)
(*    objects, and no more. A power loss leaves the backing in any state   *)
(*    since, and the database in any since its last durable commit,        *)
(*    separately.                                                          *)
(*  - No RENAME of a directory by handles crosses a set name: dcfs refuses *)
(*    it (EXDEV), as the kernel does between two mounts, since it would    *)
(*    take along all that is in it. A file's goes through, as its LINK. If *)
(*    a native program puts a directory in the file's place just before the *)
(*    call, that comes out (RaceOut): then A's directory stands for one in *)
(*    it, whose name dcfs has not recorded.                                *)
(*  - An absent name and a whole listing are part of the directory's       *)
(*    number: they are served only with its facts.                         *)
(*  - An object that dcfs creates is known to be outside from its creation *)
(*    on (it had no link below), but not here.                             *)
(*  - What changes natively does so by a name below. (A program that keeps *)
(*    f open once its name below is gone, or once the option is, is not    *)
(*    here: the limits, README.md.)                                        *)
(***************************************************************************)
EXTENDS Integers, FiniteSets, TLC

CONSTANTS
    Names,         \* of mountpoints: "A", or "A" and "B"
    In,            \* f's places in A's directory; symmetric
    MaxChanges,    \* bound on changes of the backing
    MaxStarts,     \* bound on starts
    Level,         \* rule C: the mark's dirty.needs, 1 to 3
    CommitLeavesData, \* the sync point's commit writes no file's data of
                   \* itself: only a row of 2 has it written (btrfs, ext4)
    Untold,        \* what may fail to be written with nobody but the native
                   \* program told, and the filesystem going on: subset of
                   \* {"data", "metadata"}
    Losses,        \* what may be lost with no run, or was never there: subset
                   \* of {"cache", "record"}
    Hears,         \* a sync point also asks the whole filesystem (syncfs), and
                   \* so hears of any write that has failed since it last asked
    Bugs           \* the bugs put back, by name: known_bugs/names_below_*

\* Rule A left out, or without the link count.
BugRecordsBelow == "records_below" \in Bugs
BugCountIgnored == "count_ignored" \in Bugs
\* Rule B only for what a known name leads to, as until F3078; or not at a
\* recovering start.
BugForgetsByName == "forgets_by_name" \in Bugs
BugNotAtRecovery == "not_at_recovery" \in Bugs
\* A name is served whatever its directory.
BugNamesServed == "names_served" \in Bugs
\* A LINK or RENAME that goes below leaves the kernel what it has of f; or the
\* row and the kernel lose it only after the call.
BugMoveKept == "move_kept" \in Bugs
BugMoveFirst == "move_first" \in Bugs
\* f is taken for what a RENAME brought out.
BugMovedById == "moved_by_id" \in Bugs
\* The kernel keeps a file's name outside with no timeout; dcfs records names
\* that are below; or rule C is for files alone, but at a release.
BugNameLasts == "name_lasts" \in Bugs
BugNamesRecorded == "names_recorded" \in Bugs
BugFilesAlone == "files_alone" \in Bugs
\* Rule C left out, or only while names are set, or until the next start.
BugFileUnmarked == "file_unmarked" \in Bugs
BugReleaseIgnored == "release_ignored" \in Bugs
BugReleaseForgotten == "release_forgotten" \in Bugs
\* An update over a read-only source is taken for one that synced it.
BugUpdateUnsynced == "update_unsynced" \in Bugs

VARIABLES
    disk,    \* the backing: f's links and value, the directory's value, and
             \* whether it was renamed, away from its name
    held,    \* what the next power loss leaves of it
    stuck,   \* what of it will not be written: a write failed, untold
    err,     \* a write has failed that nobody has asked the filesystem for
    db,      \* the database
    kept,    \* what the kernel has of f from this run with no timeout: its
             \* attributes ("attrs"), and, with names set, names by their places
    dbs,     \* what the next power loss leaves of it
    option,  \* the names in the administrator's mountpoints=
    run,     \* "up" or "down"
    clean,   \* the last run stopped in order
    rebooted, \* a power loss came since the last run
    op,      \* the LINK or RENAME of f that is under way
    changes, starts

vars == <<disk, held, stuck, err, db, dbs, kept, option, run, clean, rebooted,
          changes, starts, op>>

(* The database:                                                           *)
(*   f        the file's row: [known, links (0: no row), val]              *)
(*   s        the directory's: [row, known, val, outside], the last being  *)
(*            whether it is known to be outside                            *)
(*   named    the names the cache has: f's by their places, and "s"        *)
(*   out      the name it has of the directory is the new one              *)
(*   mark     dirty.needs of "f" and "s"; 0 for no row                     *)
(*   set      the last start's names                                       *)
(*   owed     a fresh cache: the next start syncs the backing first        *)
(*   old      a cache of v0.3.0, with no record of what is below a name    *)
(*   since    others were taken out on this boot                           *)
(*   heard    a write failed on this boot, or a run crashed that may have  *)
(*            heard of one: no sync point proves anything of a new mark    *)

Places == {"y"} \cup In
Objects == {"f", "s"}
NoMove == [from |-> "", to |-> "", at |-> ""]
Many == 9  \* f is not known to be outside. (NULL: one more is the same.)
Plus(links, n) == IF links = Many THEN Many ELSE links + n
Max(a, b) == IF a > b THEN a ELSE b

\* Whether the directory is below a name of `set`, `out` telling whether it
\* has been renamed.
Below(set, out) == "A" \in set /\ ~out
\* The places of f whose links native programs reach.
Native(set) == IF Below(set, disk.out) THEN In ELSE {}

\* The last run that the bound allows: no power loss comes, and no start. So
\* nothing reads what is for these, and each is one fixed value from that start
\* on: `held` and `dbs` are as the disk and the database, no write is stuck or
\* has failed, and nothing is marked. No property asks of them.
LastRun == starts = MaxStarts
\* d without what nothing reads: a value that is not known, and if `last` what
\* rule C has.
Kept(d, last) ==
    [d EXCEPT !.f.val = IF d.f.known THEN @ ELSE 0,
              !.s.val = IF d.s.known THEN @ ELSE 0,
              !.mark = IF last THEN [o \in Objects |-> 0] ELSE @,
              !.since = @ /\ ~last, !.heard = @ /\ ~last]
CommitFor(d, sync, last) ==
    LET now == Kept(d, last)
    IN db' = now /\ dbs' \in IF sync \/ last THEN {now} ELSE {now, dbs}
Commit(d, sync) == CommitFor(d, sync, LastRun)
Symmetry == Permutations(In)
\* b with what is never written left as the disk has it.
Written(b, st) ==
    [b EXCEPT !.f = IF "f" \in st THEN held.f ELSE @,
              !.links = {p \in Places : IF p \in st THEN p \in held.links
                                        ELSE p \in @},
              !.s = IF "s" \in st THEN held.s ELSE @]
Change(b, st) ==
    /\ changes < MaxChanges /\ changes' = changes + 1
    /\ disk' = b /\ stuck' = IF LastRun THEN {} ELSE st
    /\ err' = (~LastRun /\ (err \/ (Hears /\ st \ stuck # {})))
    /\ held' \in IF LastRun THEN {b} ELSE {Written(b, st), held}

-----------------------------------------------------------------------------
\* Whether an object is known to be outside.
KnownF(d) == d.f.links \notin {0, Many}
KnownS(d) == d.s.row /\ d.s.outside
\* What rule B goes by: the names of f that d has outside `set`, and whether
\* they show that an object is outside.
Outer(d, set) ==
    {p \in d.named \cap Places :
        p \in In => "s" \in d.named /\ ~Below(set, d.out)}
FileOutside(d, set) ==
    LET n == Cardinality(Outer(d, set))
    IN n > 0 /\ (n >= d.f.links \/ BugCountIgnored)
DirOutside(d, set) == d.s.row /\ "s" \in d.named /\ ~Below(set, d.out)

\* Rule C's mark of an object that needs one.
LevelNow(d) == IF d.heard THEN 3 ELSE Level
Marked(d, mark) == IF BugFileUnmarked THEN mark ELSE Max(mark, LevelNow(d))
Since(d) == d.since /\ ~BugReleaseIgnored
\* f's name at p, if dcfs records it: only if its directory is known to be
\* outside. (RecordS comes first if it is not: DirCacheFS::LookAtSide.)
Name(p) == IF \/ p = "y" \/ db.set = {} \/ KnownS(db)
              \/ BugNamesServed \/ BugNamesRecorded THEN {p} ELSE {}
\* d with what was read of f, or of the directory.
RecordF(d, links, val) ==
    LET read == [d EXCEPT !.f = [known |-> TRUE, links |-> links, val |-> val]]
        names == Cardinality(d.named \cap Places)
        outside == \/ d.set = {} \/ KnownF(d)
                   \/ names > 0 /\ (names >= links \/ BugCountIgnored)
    IN IF outside
       THEN [read EXCEPT !.mark["f"] =
                 IF (d.set # {} \/ Since(d)) /\ ~KnownF(d)
                 THEN Marked(d, @) ELSE @]
       ELSE [read EXCEPT !.f.known = BugRecordsBelow,
                         !.f.links = Many]
RecordS(d) ==
    LET outside == d.set = {} \/ KnownS(d) \/ ~Below(d.set, disk.out)
    IN [d EXCEPT
          !.s = [row |-> TRUE, known |-> outside \/ BugRecordsBelow,
                 val |-> disk.s, outside |-> outside],
          !.mark["s"] = IF /\ outside /\ ~KnownS(d)
                           /\ (d.set # {} /\ ~BugFilesAlone) \/ Since(d)
                        THEN Marked(d, @) ELSE @]
\* The kernel gets f's attributes with no timeout if the row has them.
Keep(k) == IF db'.f.known THEN k \cup {"attrs"} ELSE k

\* A fresh cache, which may still owe its first sync.
Fresh(owed) ==
    [f |-> [known |-> FALSE, links |-> 0, val |-> 0],
     s |-> [row |-> FALSE, known |-> FALSE, val |-> 0, outside |-> FALSE],
     named |-> {}, out |-> FALSE, mark |-> [o \in Objects |-> 0],
     set |-> {}, since |-> FALSE, heard |-> FALSE,
     owed |-> owed, old |-> FALSE]
FreshInit ==
    /\ disk \in [links : {{"y"}} \cup UNION {{{p}, {"y", p}} : p \in In},
                 f : {0}, s : {0}, out : {FALSE}]
    /\ held = disk /\ stuck = {} /\ err = FALSE
    /\ db = Fresh(FALSE) /\ kept = {} /\ op = NoMove
    /\ dbs = db
    /\ option = {}
    /\ run = "up" /\ clean = FALSE /\ rebooted = FALSE
    /\ changes = 0 /\ starts = 0
\* An update from v0.3.0, which recorded what is below a name as anything else.
\* It ran with the name "A" or with none, and stopped in order. One native
\* change may have come since the cache recorded what it has, and may not be on
\* the disk. The cache has some of the names. The next start finds "A" by the
\* name of its row, if the cache still has that (ReadClosedMountpoints).
UpdateInit ==
    \E links \in {{"y"}} \cup UNION {{{p}, {"y", p}} : p \in In} :
    \E named \in SUBSET (links \cup {"s"}), rows \in SUBSET Objects :
    LET was == [links |-> links, f |-> 0, s |-> 0, out |-> FALSE]
        changed == {[was EXCEPT !.s = 1]}
                   \cup (IF links \cap In = {} THEN {}
                         ELSE {[was EXCEPT !.f = 1],
                               [was EXCEPT !.links = @ \ In],
                               [was EXCEPT !.links = @ \cup In]})
    IN /\ named \cap Places # {} => "f" \in rows
       /\ named # {} /\ named # {"y"} => "s" \in rows
       /\ disk \in {was} \cup changed /\ held \in {was, disk}
       /\ stuck = {} /\ err = FALSE /\ kept = {} /\ op = NoMove
       /\ db = [Fresh(FALSE) EXCEPT
                  !.old = TRUE, !.named = named,
                  !.set = IF "s" \in named THEN {"A"} ELSE {},
                  !.f = [known |-> "f" \in rows,
                         links |-> IF "f" \in rows THEN Cardinality(links)
                                   ELSE 0,
                         val |-> 0],
                  !.s = [row |-> "s" \in rows, known |-> "s" \in rows,
                         val |-> 0, outside |-> "s" \in rows]]
       /\ dbs = db /\ option = {}
       /\ run = "down" /\ clean = TRUE /\ rebooted = FALSE
       /\ changes = (IF disk = was THEN 0 ELSE 1) /\ starts = 0
Init == FreshInit \/ ("record" \in Losses /\ UpdateInit)

-----------------------------------------------------------------------------
(* Requests. Each reads what the row does not know.                        *)

Up == run = "up" /\ op = NoMove
Same == UNCHANGED <<option, run, clean, rebooted, starts, op>>
Reads == Same /\ UNCHANGED <<disk, held, stuck, err, changes>>

\* A LOOKUP by a name: of the directory (at a set name dcfs has the row, though
\* it serves an empty directory of its own there), or of f in a directory that
\* the cache has a row of (by an NFS client's handle, if below a set name).
LookupS ==
    /\ UNCHANGED kept
    /\ Up /\ (~db.s.known \/ "s" \notin db.named)
    /\ Commit(RecordS([db EXCEPT !.named = @ \cup {"s"}, !.out = disk.out]),
              FALSE)
    /\ Reads
LookupF(p) ==
    /\ Up /\ p \in disk.links /\ (p \in In => db.s.row)
    /\ ~db.f.known \/ p \notin db.named
    /\ Commit(RecordF([db EXCEPT !.named = @ \cup Name(p)],
                      Cardinality(disk.links), disk.f), FALSE)
    /\ kept' = Keep(kept \ {"attrs"})
               \cup (IF BugNameLasts /\ db.set # {} THEN Name(p) ELSE {})
    /\ Reads
\* An NFS client's request, by handle, which asks no name.
ByHandle(o) ==
    /\ Up
    /\ IF o = "f"
       THEN /\ disk.links # {} /\ db.f.links > 0 /\ ~db.f.known
            /\ Commit(RecordF(db, Cardinality(disk.links), disk.f), FALSE)
            /\ kept' = Keep(kept \ {"attrs"})
       ELSE /\ db.s.row /\ ~db.s.known /\ Commit(RecordS(db), FALSE)
            /\ UNCHANGED kept
    /\ Reads
\* The cache loses a name (a removal that was cut short).
LoseName(n) ==
    /\ Up /\ n \in db.named
    /\ Commit([db EXCEPT !.named = @ \ {n}], FALSE)
    /\ UNCHANGED kept /\ Reads

\* A change of f through dcfs, after which its links are `links` and the
\* cache has the names `named`. `needs` is its mark, and `bound` phase 1's
\* count, which stays if phase 3 could not read the file.
ChangeF(links, val, named, needs, bound) ==
    LET marked == [db EXCEPT !.mark["f"] = Max(@, needs), !.named = named]
    IN /\ db.f.links > 0
       /\ Change([disk EXCEPT !.links = links, !.f = val],
                 stuck \ (IF val # disk.f THEN {"f"}
                          ELSE {p \in Places : (p \in links)
                                               # (p \in disk.links)}))
       /\ \/ Commit(RecordF(marked, Cardinality(links), val), TRUE)
          \/ Commit([marked EXCEPT !.f.known = FALSE, !.f.links = bound], TRUE)
       /\ Same
Write ==
    /\ Up /\ disk.links # {}
    /\ ChangeF(disk.links, disk.f + 1, db.named, 2, db.f.links)
    /\ kept' = Keep(kept)
\* A LINK of f to `to`, or its RENAME there from `from`, in up to three steps,
\* since native programs see the new name before dcfs's reply. Begin is phase 1.
\* If the move goes to or from a directory that is not known to be outside, the
\* row loses its number of links and the kernel what it has of f. Call is the
\* call; it may fail, or find that a name it had is gone, or there already.
\* Record is phase 3, which may record the name alone, or nothing (Phase3Step).
\* A move that crosses records nothing of what the call was meant to do: dcfs
\* looks up the names outside after it, as a request does (LookupF, which need
\* not come).
\* (With no names set it does what LookupF, Remove and Init do.)
Begin(from, to) ==
    LET crosses == (from \in In \/ to \in In) /\ ~KnownS(db)
        takes == crosses /\ ~BugMoveFirst
    IN /\ Up /\ changes < MaxChanges /\ db.f.links > 0 /\ db.set # {}
       /\ disk.links # {} /\ to \notin disk.links
       /\ IF from # ""
          THEN /\ from \in disk.links
               /\ from \in db.named \/ (from \in In /\ crosses)
          ELSE db.f.links <= Cardinality(Places) \/ db.f.links = Many
             \* (a bound on what LINKs that fail add up to)
       /\ Commit([db EXCEPT
                    !.f.known = @ /\ BugMoveFirst,
                    !.f.links = IF takes THEN Many
                                ELSE Plus(@, IF from = "" /\ ~BugMoveFirst
                                             THEN 1 ELSE 0),
                    !.mark["f"] = Max(@, 1),
                    !.named = @ \ {from, to}], TRUE)
       /\ kept' = IF takes /\ ~BugMoveKept THEN kept \ {"attrs"} ELSE kept
       /\ op' = [from |-> from, to |-> to,
                 at |-> IF crosses /\ ~BugMoveFirst /\ ~BugMovedById
                        THEN "crossing" ELSE "begun"]
    /\ UNCHANGED <<disk, held, stuck, err, option, run, clean, rebooted,
                   changes, starts>>
Call ==
    /\ run = "up" /\ op.at \in {"crossing", "begun"}
    /\ LET links == (disk.links \ {op.from}) \cup {op.to}
           done == IF op.at = "begun" THEN [op EXCEPT !.at = "made"] ELSE NoMove
       IN \/ /\ op.to \notin disk.links
             /\ IF op.from = "" THEN disk.links # {} ELSE op.from \in disk.links
             /\ Change([disk EXCEPT !.links = links], stuck \ {op.from, op.to})
             /\ kept' = IF op.from \in kept
                        THEN (kept \ {op.from}) \cup {op.to} ELSE kept
             /\ op' = done
          \/ \* Another file was put in its place, and is moved.
             /\ BugMovedById /\ op.from \in In \ disk.links /\ op' = done
             /\ UNCHANGED <<disk, held, stuck, err, changes, kept>>
          \/ /\ op' = NoMove
             /\ UNCHANGED <<disk, held, stuck, err, changes, kept>>
    /\ UNCHANGED <<db, dbs, option, run, clean, rebooted, starts>>
Record ==
    /\ run = "up" /\ op.at = "made" /\ op' = NoMove
    /\ LET named == [db EXCEPT !.named = @ \cup Name(op.to)]
       IN \/ /\ disk.links # {}
             /\ Commit(RecordF(named, Cardinality(disk.links), disk.f), TRUE)
          \/ Commit(named, TRUE)
          \/ UNCHANGED <<db, dbs>>
    /\ kept' = Keep(kept)
    /\ UNCHANGED <<disk, held, stuck, err, option, run, clean, rebooted,
                   changes, starts>>
\* (A name in a directory that is not known to be outside is asked for first.)
Remove(p) ==
    /\ Up /\ p \in disk.links
    /\ p \in db.named \/ (p \in In /\ ~KnownS(db))
    /\ Cardinality(disk.links) > 1
    /\ ChangeF(disk.links \ {p}, disk.f, db.named \ {p}, 1,
               Plus(db.f.links, -1))
    /\ kept' = Keep(kept \ {p})
\* `mv` of the directory, whose name is not set.
MoveOut ==
    /\ Up /\ ~disk.out /\ "A" \notin db.set
    /\ "s" \in db.named /\ db.s.row
    /\ Change([disk EXCEPT !.out = TRUE], stuck)
    /\ Commit([db EXCEPT !.out = TRUE, !.mark["s"] = Max(@, 1)], TRUE)
    /\ UNCHANGED kept /\ Same
\* A RENAME that is a file's when dcfs asks, and a directory's when it calls.
\* Phase 1 is durable, and dcfs looks the name up after it (LookupS, which need
\* not come).
RaceOut ==
    /\ Up /\ Below(db.set, disk.out) /\ "s" \notin db.named
    /\ Change([disk EXCEPT !.out = TRUE], stuck)
    /\ Commit(db, TRUE) /\ UNCHANGED kept /\ Same

\* A sync point: what its scheme proves of each marked object is durable, and
\* the mark goes. (A directory's fsync has the names in it written, and where
\* the directory itself is.) If it hears of a failed write, no mark goes until a
\* reboot (dirty.needs = 3).
Sync ==
    /\ Up /\ ~LastRun /\ \E o \in Objects : db.mark[o] \in {1, 2}
    /\ LET goes == {o \in Objects : db.mark[o] \in {1, 2}}
           data == /\ "f" \in goes
                   /\ db.mark["f"] = 2 \/ ~CommitLeavesData
       IN /\ held' = Written(
                 [links |-> {p \in Places :
                               IF "f" \in goes \/ (p \in In /\ "s" \in goes)
                               THEN p \in disk.links ELSE p \in held.links},
                  f |-> IF data THEN disk.f ELSE held.f,
                  s |-> IF "s" \in goes THEN disk.s ELSE held.s,
                  out |-> IF "s" \in goes THEN disk.out ELSE held.out], stuck)
          /\ Commit([db EXCEPT
                       !.heard = @ \/ err,
                       !.mark = [o \in Objects |->
                         IF o \notin goes THEN @[o] ELSE IF err THEN 3 ELSE 0]],
                    FALSE)
    /\ err' = FALSE
    /\ UNCHANGED <<disk, stuck, kept, changes>> /\ Same

-----------------------------------------------------------------------------
(* Native changes below the names, whether dcfs runs or not: from the      *)
(* start that sets a name to the one that takes it out.                    *)

Failing(what, kind) == IF kind \in Untold THEN {{}, {what}} ELSE {{}}
NativeStep ==
    /\ \/ /\ disk.links \cap Native(db.set) # {}
          /\ \/ \E e \in Failing("f", "data") :
                   Change([disk EXCEPT !.f = @ + 1], (stuck \ {"f"}) \cup e)
             \/ \E p \in disk.links \cap Native(db.set) :
                   \E e \in Failing(p, "metadata") :
                      Change([disk EXCEPT !.links = @ \ {p}],
                             (stuck \ {p}) \cup e)
             \/ Change([disk EXCEPT !.links = @ \cup Native(db.set)],
                       stuck \ Native(db.set))
       \/ /\ Below(db.set, disk.out)
          /\ \E e \in Failing("s", "metadata") :
                Change([disk EXCEPT !.s = @ + 1], stuck \cup e)
    /\ UNCHANGED <<db, dbs, kept>> /\ Same

\* The administrator changes the option, between two runs.
Configure ==
    /\ run = "down" /\ option' \in SUBSET Names \ {option}
    /\ UNCHANGED <<disk, held, stuck, err, db, dbs, kept, run, clean, rebooted,
                   changes, starts, op>>
\* The administrator deletes the cache. (Not in a configuration in which a write
\* may fail untold: a fresh cache's sync need not hear of it either.)
DeleteCache ==
    /\ "cache" \in Losses
    /\ run = "down" /\ ~db.owed
    /\ db' = Fresh(TRUE) /\ dbs' = db'
    /\ UNCHANGED <<disk, held, stuck, err, kept, option, run, clean, rebooted,
                   changes, starts, op>>

-----------------------------------------------------------------------------
(* The end of a run, and the start. (LastRun has no end: nothing but the   *)
(* option and the cache may change after it, and no property but TypeOK    *)
(* asks anything of a dcfs that is down.)                                  *)

Stop ==
    /\ Up /\ ~LastRun /\ run' = "down" /\ clean' = TRUE /\ kept' = {}
    /\ Commit(db, TRUE)
    /\ UNCHANGED <<disk, held, stuck, err, option, rebooted, changes, starts,
                   op>>
\* A sync point may have heard of a failed write, and recorded nothing yet.
Crash ==
    /\ run = "up" /\ ~LastRun
    /\ run' = "down" /\ clean' = FALSE /\ err' \in {err, FALSE}
    /\ kept' = {} /\ op' = NoMove
    /\ UNCHANGED <<disk, held, stuck, db, dbs, option, rebooted, changes,
                   starts>>
PowerLoss ==
    /\ ~LastRun
    /\ run' = "down" /\ clean' = FALSE /\ rebooted' = TRUE
    /\ disk' = held /\ held' = held /\ stuck' = {} /\ err' = FALSE
    /\ kept' = {} /\ op' = NoMove
    /\ db' = dbs /\ dbs' = dbs
    /\ UNCHANGED <<option, changes, starts>>

\* A start that recovers forgets what marked rows say, their names, and the
\* names in them. The marks stay until a sync point: after a reboot, which
\* shows what the disk has, as the least (ReviseNeeds).
Recovered(d) ==
    IF clean /\ ~rebooted THEN d
    ELSE LET marked == {o \in Objects : d.mark[o] > 0}
         IN [d EXCEPT
               !.f.known = @ /\ "f" \notin marked,
               !.s.known = @ /\ "s" \notin marked,
               !.named = {p \in @ : /\ p \in {"s"} \cup In => "s" \notin marked
                                    /\ p \in Places => "f" \notin marked},
               !.mark = [o \in Objects |->
                           IF @[o] = 0 THEN 0 ELSE IF rebooted THEN 1
                           ELSE IF Hears THEN 3 ELSE @[o]]]
\* Rule B, for the names `set`.
Forgotten(d, set) ==
    LET f == \/ d.f.links = 0 \/ FileOutside(d, set)
             \/ (BugForgetsByName /\ d.named \cap In = {})
        s == \/ ~d.s.row \/ DirOutside(d, set)
             \/ BugForgetsByName /\ "s" \notin d.named
    IN [d EXCEPT
          !.f.known = @ /\ f,
          !.f.links = IF f THEN @ ELSE Many,
          !.s.known = @ /\ s,
          !.s.outside = @ /\ s,
          !.named = @ \ ((IF Below(set, d.out) THEN {"s"} ELSE {})
                         \cup (IF DirOutside(d, set) THEN {} ELSE In))]
\* The first start with a cache of v0.3.0 syncs the backing first too, unless
\* the source is read-only. Then a change from before may be in memory alone,
\* with nothing to say so: it is as if a name had been taken out.
Start == \E synced \in {TRUE} \cup (IF db.old THEN {FALSE} ELSE {}) :
    /\ run = "down" /\ ~LastRun /\ starts' = starts + 1
    /\ run' = "up" /\ clean' = FALSE /\ rebooted' = FALSE
    /\ LET recovers == ~clean \/ rebooted
           past == option \cup db.set
           last == starts + 1 = MaxStarts
           d == [Recovered(db) EXCEPT
                   !.heard = Hears /\ ~rebooted /\ (@ \/ ~clean),
                   !.set = option, !.owed = FALSE,
                   !.old = FALSE,
                   !.since = \/ db.set \ option # {}
                             \/ ~synced /\ ~BugUpdateUnsynced
                             \/ @ /\ ~rebooted /\ ~BugReleaseForgotten]
           doubts == recovers /\ \E o \in Objects : db.mark[o] > 0
       IN /\ CommitFor(IF \/ option \ db.set # {} \/ db.old
                          \/ doubts /\ past # {} /\ ~BugNotAtRecovery
                       THEN Forgotten(d, past) ELSE d, TRUE, last)
          /\ held' = IF last \/ db.owed \/ (db.old /\ synced) THEN disk
                     ELSE held
          /\ stuck' = IF last THEN {} ELSE stuck
          /\ err' = (err /\ ~last)
    /\ UNCHANGED <<disk, kept, option, changes, op>>

Next ==
    \/ LookupS
    \/ \E p \in Places : LookupF(p) \/ Remove(p)
    \/ \E from \in Places \cup {""}, to \in Places : Begin(from, to)
    \/ Call \/ Record \/ RaceOut
    \/ \E o \in Objects : ByHandle(o)
    \/ \E n \in Places \cup {"s"} : LoseName(n)
    \/ Write \/ MoveOut \/ Sync \/ NativeStep \/ Configure
    \/ DeleteCache
    \/ Stop \/ Crash \/ PowerLoss \/ Start

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties.                                                             *)

BackingOK(b) ==
    /\ b.links \subseteq Places /\ b.f \in Nat
    /\ b.s \in Nat /\ b.out \in BOOLEAN
TypeOK ==
    /\ BackingOK(disk) /\ BackingOK(held)
    /\ stuck \subseteq Places \cup {"f", "s"}
    /\ db.f \in [known : BOOLEAN, links : Nat, val : Nat]
    /\ db.s \in [row : BOOLEAN, known : BOOLEAN, val : Nat, outside : BOOLEAN]
    /\ db.named \subseteq Places \cup {"s"} /\ db.out \in BOOLEAN
    /\ db.mark \in [Objects -> 0..3]
    /\ db.set \subseteq Names /\ db.since \in BOOLEAN
    /\ db.heard \in BOOLEAN /\ err \in BOOLEAN
    /\ kept \subseteq Places \cup {"attrs"}
    /\ op \in [from : Places \cup {""}, to : Places \cup {""},
              at : {"", "crossing", "begun", "made"}]
    /\ db.owed \in BOOLEAN /\ db.old \in BOOLEAN
    /\ option \subseteq Names
    /\ run \in {"up", "down"} /\ clean \in BOOLEAN /\ rebooted \in BOOLEAN

\* What a running dcfs has of an object, and so serves with no look at the
\* backing, is what the backing has.
ServedIsTrue ==
    run = "up" =>
        /\ db.f.known => /\ db.f.links = Cardinality(disk.links)
                         /\ db.f.val = disk.f
        /\ db.s.known => db.s.val = disk.s

\* What is known to be outside cannot change natively, so the kernel may have it
\* with no timeout; and nothing else has facts.
OnlyOutsideRecorded ==
    run = "up" /\ db.set # {} =>
        /\ db.f.known \/ KnownF(db) => disk.links \cap Native(db.set) = {}
        /\ db.s.known \/ KnownS(db) => ~Below(db.set, disk.out)
        /\ "attrs" \in kept => disk.links \cap Native(db.set) = {}

\* A name that a running dcfs serves with no look at the backing is there.
ServedNamesTrue ==
    run = "up" =>
        LET all == db.set = {} \/ KnownS(db) \/ BugNamesServed
        IN db.named \cap (IF all THEN Places ELSE {"y"}) \subseteq disk.links

\* So is a name that the kernel has with no timeout.
KeptNamesTrue == kept \cap Places \subseteq disk.links

\* What the cache says of the way to a directory, by which a RENAME across a set
\* name is refused, is so. (Where it says nothing, dcfs asks the backing.)
SidesTrue ==
    run = "up" /\ "s" \in db.named =>
        Below(db.set, db.out) = Below(db.set, disk.out)
=============================================================================
