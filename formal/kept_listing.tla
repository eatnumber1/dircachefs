\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE kept_listing ----------------------------
(***************************************************************************)
(* The listing of one directory D that the kernel keeps (row F3259): dcfs *)
(* answers an OPENDIR with FOPEN_CACHE_DIR and FOPEN_KEEP_CACHE, and a     *)
(* later reading of D asks dcfs nothing. README.md, "The kept listing      *)
(* model", explains it. kcache.tla has the kernel's other caches.          *)
(*                                                                         *)
(* The kernel (Linux v6.18, fs/fuse/readdir.c): fuse_readdir_cached,       *)
(* fuse_add_dirent_to_cache, fuse_readdir_cache_end, fuse_rdc_reset; dir.c *)
(* fuse_dir_changed; inode.c fuse_reverse_inval_inode. The entries of the  *)
(* replies to one reading after another go to pages of D's page cache. A   *)
(* reading that begins at offset 0 throws the listing away if D's          *)
(* i_version or its mtime is not what it was when the listing was begun.   *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - A name has one place for good, and its offset is the place: an       *)
(*    offset is a dentry's row id, and ascends. Place 0 is "..", which has *)
(*    the inode number of D's parent.                                      *)
(*  - A reply has one entry, or none at the end. A longer one is the same  *)
(*    as several with nothing between them.                                *)
(*  - What dcfs answers is what the backing holds (dcfs.tla, listing.tla). *)
(*  - An entry starts a page or goes to the last one, as it may.           *)
(*  - D's attributes do not expire (26.40c).                               *)
(*  - A page goes only when dcfs drops it, and a reading amid the listing  *)
(*    needs the pages before its own. The end is asked of dcfs only by a   *)
(*    reading that is there. A name is never replaced with another object. *)
(*    The review of this model tried it without these four, and it held.   *)
(*  - dcfs notices a change behind it at once. Until it does, the kernel   *)
(*    serves the old listing. A move of D behind it is not modelled.       *)
(*  - Not modelled: the access time that a kept listing does not stamp.    *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Places,       \* the names' places, 1..N
    Readers,      \* open directories
    MaxChanges,   \* bound on D's changes
    Behind,       \* TRUE: D may change behind dcfs while a reply of dcfs's to
                  \* a READDIR is on its way to the kernel
    Bugs          \* the rules left out (BugKinds)

BugKinds == {"error_keeps_listing", \* a change that is answered with an error
                                    \* drops D's attributes alone, as until
                                    \* F3259
             "move_keeps_listing",  \* a move of D to another parent drops no
                                    \* listing
             "change_keeps_part"}   \* a change that succeeds drops nothing:
                                    \* the kernel compares versions at offset
                                    \* 0 alone, so a reading that is past it
                                    \* is given the rest of a listing that
                                    \* another began before the change
ASSUME Bugs \subseteq BugKinds /\ 0 \notin Places
Bug(x) == x \in Bugs

None == [k |-> "none"]
End == [k |-> "end"]
Entry(p, v) == [k |-> "entry", p |-> p, v |-> v]
AnyEntry == {Entry(p, v) : p \in Places \cup {0}, v \in 0..1}

VARIABLES
    names,    \* the places that hold a name on the backing
    parent,   \* D's parent there
    mtime,    \* D's mtime there
    changes,  \* D's changes so far
    kMtime,   \* the kernel's mtime of D
    kStale,   \* it is marked stale (inval_mask)
    kVersion, \* D's i_version
    pages,    \* the kept listing's pages: [es: entries, here: still cached]
    end,      \* rdc.pos: the offset that the next entry must follow
    whole,    \* rdc.cached: the listing has its end
    begun,    \* rdc.mtime and rdc.iversion
    listed,   \* dcfs's: it answered a READDIR of D since it last dropped D's
              \* pages at a change, so the kernel may have some
    r         \* r[i]: a reader: [on: it reads; pos: its offset; fly: dcfs's
              \* reply that the kernel has yet to take in; got: the entries it
              \* was given; must: those there all the time; may: those there
              \* at some time; twice: it was given a place twice]

vars == <<names, parent, mtime, changes, kMtime, kStale, kVersion, pages, end,
          whole, begun, listed, r>>
backing == <<names, parent, mtime, changes>>
attrs == <<kMtime, kStale, kVersion>>
listing == <<pages, end, whole, begun>>

Current == {Entry(0, parent)} \cup {Entry(p, 0) : p \in names}

TypeOK ==
    /\ names \subseteq Places /\ parent \in 0..1
    /\ mtime \in 0..MaxChanges /\ changes \in 0..MaxChanges
    /\ kMtime \in 0..MaxChanges /\ kStale \in BOOLEAN
    /\ kVersion \in 0..MaxChanges
    /\ \A i \in DOMAIN pages : /\ pages[i].here \in BOOLEAN
                               /\ \A j \in DOMAIN pages[i].es :
                                      pages[i].es[j] \in AnyEntry
    /\ end \in Nat /\ whole \in BOOLEAN
    /\ begun \in [m : 0..MaxChanges, v : 0..MaxChanges] /\ listed \in BOOLEAN
    /\ \A i \in Readers :
          /\ r[i].on \in BOOLEAN /\ r[i].pos \in Nat
          /\ r[i].fly \in AnyEntry \cup {None, End}
          /\ r[i].got \subseteq AnyEntry
          /\ r[i].must \subseteq AnyEntry /\ r[i].may \subseteq AnyEntry
          /\ r[i].twice \in BOOLEAN

Idle == [on |-> FALSE, pos |-> 0, fly |-> None, got |-> {}, must |-> {},
         may |-> {}, twice |-> FALSE]

Init ==
    /\ names \in SUBSET Places /\ parent = 0 /\ mtime = 0 /\ changes = 0
    /\ kMtime = 0 /\ kStale = TRUE /\ kVersion = 0
    /\ pages = <<>> /\ end = 0 /\ whole = FALSE
    /\ begun = [m |-> 0, v |-> 0] /\ listed = FALSE
    /\ r = [i \in Readers |-> Idle]

-----------------------------------------------------------------------------
(* A reading.                                                              *)

\* dcfs's answer to a READDIR at offset `pos`.
Answer(pos) ==
    LET left == {e \in Current : e.p >= pos}
    IN IF left = {} THEN End
       ELSE CHOOSE e \in left : \A f \in left : e.p <= f.p

\* Reader i is given `x`.
Given(i, x) ==
    IF x = End THEN [r[i] EXCEPT !.on = FALSE, !.fly = None]
    ELSE [r[i] EXCEPT !.pos = x.p + 1, !.fly = None, !.got = @ \cup {x},
                      !.twice = @ \/ \E e \in r[i].got : e.p = x.p]

\* An opendir(3) or a rewinddir(3).
Begin(i) ==
    /\ ~r[i].on
    /\ r' = [r EXCEPT ![i] = [Idle EXCEPT !.on = TRUE, !.must = Current,
                                          !.may = Current]]
    /\ UNCHANGED <<backing, attrs, listing, listed>>

\* The page and the place in it of the kept entry that a reading at `pos` is
\* to have, <<0, 0>> if the listing is over there, and {} if it never says
\* what follows `pos` (fuse_parse_cache's FOUND_NONE).
Kept(pos) ==
    LET at == {<<g, j>> \in (DOMAIN pages) \X (1..Cardinality(Places) + 1) :
                  j \in DOMAIN pages[g].es}
        follows(x) == IF x[2] > 1 THEN pages[x[1]].es[x[2] - 1].p + 1
                      ELSE IF x[1] = 1 THEN 0
                      ELSE LET q == pages[x[1] - 1].es
                           IN q[Len(q)].p + 1
        here == {x \in at : follows(x) = pos}
    IN IF here # {} THEN here ELSE IF pos = end THEN {<<0, 0>>} ELSE {}

\* The pages that the search for `pos` goes through are there: it begins at the
\* first.
PagesThere(pos) ==
    \A g \in DOMAIN pages :
        (\A x \in Kept(pos) : x[1] = 0 \/ g <= x[1]) => pages[g].here

\* A getdents64(2) of reader i. At offset 0 the kernel reads D's attributes if
\* they are stale (FUSE_AUTO_INVAL_DATA) and looks whether the listing is of the
\* D that it knows. It serves the listing, or asks dcfs.
Getdents(i) ==
    /\ r[i].on /\ r[i].fly = None
    /\ LET pos == r[i].pos
           m == IF pos = 0 /\ kStale THEN mtime ELSE kMtime
           drop == whole /\ (\/ pos = 0 /\ begun # [m |-> m, v |-> kVersion]
                             \/ ~PagesThere(pos))
           serve == whole /\ ~drop /\ Kept(pos) # {}
           starts == pos = 0 /\ (drop \/ (~whole /\ pages = <<>>))
       IN /\ kMtime' = m
          /\ kStale' = (kStale /\ pos # 0)
          /\ IF drop THEN pages' = <<>> /\ end' = 0 /\ whole' = FALSE
             ELSE UNCHANGED <<pages, end, whole>>
          /\ begun' = IF starts THEN [m |-> m, v |-> kVersion] ELSE begun
          /\ listed' = (listed \/ ~serve)
          /\ r' = [r EXCEPT ![i] =
                IF serve
                THEN LET x == CHOOSE x \in Kept(pos) : TRUE
                     IN Given(i, IF x = <<0, 0>> THEN End
                                 ELSE pages[x[1]].es[x[2]])
                ELSE [@ EXCEPT !.fly = Answer(pos)]]
    /\ UNCHANGED <<backing, kVersion>>

\* The kernel takes dcfs's reply in: it keeps an entry that follows the last one
\* kept, if that one's page is there or the entry starts a page.
TakeIn(i) ==
    /\ r[i].fly # None
    /\ LET x == r[i].fly
           adds == ~whole /\ r[i].pos = end
           n == Len(pages)
       IN /\ r' = [r EXCEPT ![i] = Given(i, x)]
          /\ IF ~adds THEN UNCHANGED listing
             ELSE IF x = End
             THEN whole' = TRUE /\ UNCHANGED <<pages, end, begun>>
             ELSE \/ /\ pages' = Append(pages, [es |-> <<x>>, here |-> TRUE])
                     /\ end' = x.p + 1
                     /\ UNCHANGED <<whole, begun>>
                  \/ /\ n > 0
                     /\ IF pages[n].here
                        THEN /\ pages' = [pages EXCEPT ![n].es = Append(@, x)]
                             /\ end' = x.p + 1
                        ELSE UNCHANGED <<pages, end>>
                     /\ UNCHANGED <<whole, begun>>
    /\ UNCHANGED <<backing, attrs, listed>>

-----------------------------------------------------------------------------
(* Changes of D.                                                           *)

\* D's i_rwsem: a program's change of D, or move of it, waits for each
\* getdents64(2) of it and keeps others out until dcfs has replied
\* (fs/namei.c:vfs_rename locks a directory that gets another parent).
Locked == \A i \in Readers : r[i].fly = None

\* What the readers may and must be given, after a change to `now`.
Seen(now) == [i \in Readers |->
    IF r[i].on THEN [r[i] EXCEPT !.must = @ \cap now, !.may = @ \cup now]
    ELSE r[i]]

Toggled(p) == IF p \in names THEN names \ {p} ELSE names \cup {p}

\* The mtime stays if the change before was in the same tick of the clock.
NamesChange(p) ==
    /\ changes < MaxChanges
    /\ names' = Toggled(p) /\ parent' = parent /\ changes' = changes + 1
    /\ mtime' \in {mtime, mtime + 1}
    /\ r' = Seen({Entry(0, parent)} \cup {Entry(q, 0) : q \in Toggled(p)})

\* dcfs's notify_inval_inode of D: its attributes, and with `all` its pages.
Dropped(all) ==
    /\ kStale' = TRUE
    /\ pages' = IF all THEN [g \in DOMAIN pages |->
                                [pages[g] EXCEPT !.here = FALSE]]
                ELSE pages
    /\ UNCHANGED <<kMtime, kVersion, end, whole, begun>>

\* A create, a removal, a rename: fuse_dir_changed. dcfs drops the pages before
\* it replies, if it has answered a READDIR since it last did.
Change(p) ==
    /\ Locked /\ NamesChange(p)
    /\ kStale' = TRUE /\ kVersion' = kVersion + 1
    /\ IF listed /\ ~Bug("change_keeps_part")
       THEN pages' = [g \in DOMAIN pages |->
                         [pages[g] EXCEPT !.here = FALSE]]
       ELSE pages' = pages
    /\ listed' = FALSE
    /\ UNCHANGED <<kMtime, end, whole, begun>>

\* One that changed the backing and is answered with an error. The kernel does
\* nothing by itself. A change behind dcfs is one too if no reply is on its
\* way: dcfs drops what the kernel has when it notices.
FailedChange(p) ==
    /\ Locked /\ NamesChange(p) /\ Dropped(~Bug("error_keeps_listing"))
    /\ UNCHANGED listed

\* D moves to another parent, which changes neither its mtime nor its i_version.
Move ==
    /\ Locked /\ changes < MaxChanges
    /\ parent' = 1 - parent /\ changes' = changes + 1
    /\ r' = Seen({Entry(0, 1 - parent)} \cup {Entry(q, 0) : q \in names})
    /\ Dropped(~Bug("move_keeps_listing"))
    /\ UNCHANGED <<names, mtime, listed>>

\* A change behind dcfs with replies on their way, which no lock of the kernel's
\* holds off. The kernel adds them to the listing after dcfs dropped it.
ChangeBehind(p) ==
    Behind /\ NamesChange(p) /\ Dropped(TRUE) /\ UNCHANGED listed

Next ==
    \/ \E i \in Readers : Begin(i) \/ Getdents(i) \/ TakeIn(i)
    \/ \E p \in Places : Change(p) \/ FailedChange(p) \/ ChangeBehind(p)
    \/ Move

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties.                                                             *)

\* What a reading that begins now would be given with no request to READDIR.
Serves ==
    /\ whole /\ pages # <<>> /\ pages[1].here
    /\ begun = [m |-> IF kStale THEN mtime ELSE kMtime, v |-> kVersion]

EntriesOf(g) == {pages[g].es[j] : j \in DOMAIN pages[g].es}

\* It is D's listing now: each page before the first that is missing, and with
\* none missing the whole.
KeptListingCurrent ==
    Serves =>
        /\ \A g \in DOMAIN pages :
              (\A h \in 1..g : pages[h].here) => EntriesOf(g) \subseteq Current
        /\ (\A g \in DOMAIN pages : pages[g].here) =>
              UNION {EntriesOf(g) : g \in DOMAIN pages} = Current

\* A reading gives each name that was there all the time, no name that never
\* was, and none twice (readdir(3)).
ReadingWhole ==
    \A i \in Readers :
        /\ r[i].got \subseteq r[i].may /\ ~r[i].twice
        /\ (~r[i].on /\ r[i].pos > 0) => r[i].must \subseteq r[i].got

\* Reach witnesses, expected violated: a reading is served from the kept
\* listing, and one whose pages were dropped goes on with dcfs.
KeptUnserved == ~(Serves /\ \E i \in Readers : r[i].on /\ r[i].pos = 0)
DroppedUnreached == ~(whole /\ \E g \in DOMAIN pages : ~pages[g].here
                      /\ \E i \in Readers : r[i].on /\ r[i].pos > 0)
=============================================================================
