\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE handle_walks ----------------------------
(***************************************************************************)
(* A handle from below a name of dcfs.mountpoints is opened (README.md,    *)
(* "The handle walks model"; dcfs/handle_walks.h). One such name M and the *)
(* objects at the names in it, which native programs move, replace and     *)
(* link through the mount over M, with no request. To open one by its      *)
(* handle the kernel connects it to the root: it opens M, reads its names, *)
(* closes it and looks the object's name up. To every program M is empty,  *)
(* so dcfs gives the names of what the kernel holds to that listing alone, *)
(* told by its open, and notes them; a noted name is then found by all.    *)
(*                                                                         *)
(* Claimed: every walk finds its object, unless a native program changed   *)
(* the object's names under it (HandlesOpen); what a program finds in M is *)
(* there (TrueNames), and has been opened by its handle and is still held  *)
(* (OnlyHeld).                                                             *)
(*                                                                         *)
(* The order of a walk's requests is the kernel's (Pinned:                 *)
(* ExpiringFuseHandlesTest.TheWalksThreadLooksTheNameUpAfterItsListing).   *)
(*                                                                         *)
(* Left out: whom M's own mode lets search it, which the kernel checks for *)
(* every lookup, a walk's too; more than one directory between an object   *)
(* and the root (each is a walk like this one); M's removal.               *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS
    Walkers,    \* threads that open by handle; a program is any thread
    Names,      \* the names in M
    Handled,    \* the objects that a client has a handle of
    Others,     \* those that nobody has
    Bugs        \* the rules left out (known_bugs/handle_walks_*), of:
                \*  "until_release": the listing's close ends what it noted
                \*  "until_found": so does the first lookup
                \*  "not_forgotten": an object's last FORGET does not
                \*  "by_name": a noted name finds whatever is there now
                \*  "by_note": a noted name finds what was there

VARIABLES
    at,       \* the object at each name, or None
    walk,     \* each walker's open: [state, obj, name, moved]
    closing,  \* the listings still to be closed: what each noted
    noted,    \* the object that a walk's listing had at each name, or None
    held,     \* the objects with a nodeid that the kernel holds
    shown     \* what a program's lookup just now found: {<<name, object>>}

vars == <<at, walk, closing, noted, held, shown>>

None == "none"
Objects == Handled \cup Others
Idle == [state |-> "idle", obj |-> None, name |-> None, moved |-> FALSE]

ASSUME /\ IsFiniteSet(Walkers) /\ Handled \cap Others = {}
       /\ None \notin Objects \cup Names

TypeOK ==
    /\ at \in [Names -> Objects \cup {None}]
    /\ walk \in [Walkers -> [state : {"idle", "begun", "listed", "open",
                                      "stale"},
                             obj : Handled \cup {None},
                             name : Names \cup {None}, moved : BOOLEAN]]
    /\ closing \in [Walkers -> SUBSET Names]
    /\ noted \in [Names -> Objects \cup {None}]
    /\ held \subseteq Objects
    /\ shown \subseteq (Names \X Objects)

Init ==
    /\ at \in [Names -> Objects \cup {None}]
    /\ walk = [w \in Walkers |-> Idle]
    /\ closing = [w \in Walkers |-> {}]
    /\ noted = [n \in Names |-> None]
    /\ held = {} /\ shown = {}

\* What a LOOKUP of `n` in M answers (DirCacheFS::ServeMountpoint), or None.
Found(n) ==
    IF noted[n] = None THEN None
    ELSE IF "by_note" \in Bugs THEN noted[n]
    ELSE IF "by_name" \in Bugs \/ at[n] = noted[n] THEN at[n] ELSE None

Unnoted(names) ==
    [n \in Names |-> IF n \in names THEN None ELSE noted[n]]

\* LOOKUP "." and ".." of the object.
Begin(w, o) ==
    /\ walk[w].state = "idle"
    /\ walk' = [walk EXCEPT ![w] = [Idle EXCEPT !.state = "begun", !.obj = o]]
    /\ held' = held \cup {o} /\ shown' = {}
    /\ UNCHANGED <<at, closing, noted>>

\* OPENDIR and READDIR of M: of the listed names the kernel takes one that is
\* the object's (its inode number), if there is one.
List(w) ==
    LET listed == {n \in Names : at[n] \in held}
        mine == {n \in Names : at[n] = walk[w].obj}
    IN
    /\ walk[w].state = "begun" /\ closing[w] = {}
    /\ noted' = [n \in Names |-> IF n \in listed THEN at[n] ELSE noted[n]]
    /\ closing' = [closing EXCEPT ![w] = listed]
    /\ \/ \E n \in mine :
            walk' = [walk EXCEPT ![w].state = "listed", ![w].name = n,
                                 ![w].moved = FALSE]
       \/ mine = {} /\ walk' = [walk EXCEPT ![w].state = "stale",
                                            ![w].moved = TRUE]
    /\ shown' = {} /\ UNCHANGED <<at, held>>

\* It comes at any time after the listing.
Releasedir(w) ==
    /\ closing[w] # {}
    /\ closing' = [closing EXCEPT ![w] = {}]
    /\ noted' = IF "until_release" \in Bugs THEN Unnoted(closing[w]) ELSE noted
    /\ shown' = {} /\ UNCHANGED <<at, walk, held>>

\* The lookup that ends the walk. The kernel may send it twice: a dentry of the
\* name that it has is asked for again first.
Find(w) ==
    LET n == walk[w].name IN
    /\ walk[w].state = "listed"
    /\ \E twice \in BOOLEAN :
         walk' = [walk EXCEPT
                    ![w].state = IF Found(n) # walk[w].obj THEN "stale"
                                 ELSE IF twice THEN "listed" ELSE "open"]
    /\ noted' = IF "until_found" \in Bugs THEN Unnoted({n}) ELSE noted
    /\ shown' = {} /\ UNCHANGED <<at, closing, held>>

Close(w) ==
    /\ walk[w].state \in {"open", "stale"}
    /\ walk' = [walk EXCEPT ![w] = Idle]
    /\ shown' = {} /\ UNCHANGED <<at, closing, noted, held>>

\* The kernel holds an object while a walk or an open does, and may for longer.
Forget(o) ==
    /\ o \in held /\ \A w \in Walkers : walk[w].obj # o
    /\ held' = held \ {o}
    /\ noted' = IF "not_forgotten" \in Bugs THEN noted
                ELSE [n \in Names |-> IF noted[n] = o THEN None ELSE noted[n]]
    /\ shown' = {} /\ UNCHANGED <<at, walk, closing>>

\* A program's lookup in M.
Look(n) ==
    /\ shown' = IF Found(n) = None THEN {} ELSE {<<n, Found(n)>>}
    /\ UNCHANGED <<at, walk, closing, noted, held>>

\* A native change: an object is put at a name, or the name removed. (A rename
\* is a link and a removal.)
Native(n, o) ==
    /\ at[n] # o
    /\ at' = [at EXCEPT ![n] = o]
    /\ walk' = [w \in Walkers |->
                  IF walk[w].state = "listed" /\ walk[w].name = n
                  THEN [walk[w] EXCEPT !.moved = TRUE] ELSE walk[w]]
    /\ shown' = {} /\ UNCHANGED <<closing, noted, held>>

Next ==
    \/ \E w \in Walkers :
         \/ \E o \in Handled : Begin(w, o)
         \/ List(w) \/ Releasedir(w) \/ Find(w) \/ Close(w)
    \/ \E o \in Handled : Forget(o)
    \/ \E n \in Names : Look(n)
    \/ \E n \in Names, o \in Objects \cup {None} : Native(n, o)

Spec == Init /\ [][Next]_vars

HandlesOpen == \A w \in Walkers : walk[w].state = "stale" => walk[w].moved
TrueNames == \A <<n, o>> \in shown : at[n] = o
OnlyHeld == \A <<n, o>> \in shown : o \in held
=============================================================================
