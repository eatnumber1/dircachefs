\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE subvol_pins -----------------------------
(***************************************************************************)
(* The attributes of the btrfs subvolumes below SOURCE, which dcfs serves  *)
(* as stub directories (the clone-of-SOURCE plan's slices S5a and S5d;     *)
(* russ, 2026-12-15, its Q3 refined: "Yes. Option 2."). README.md ("The    *)
(* pinned subvolume roots model") explains it; this comment says what is  *)
(* in it.                                                                  *)
(*                                                                         *)
(* A probe of a name that holds a subvolume (a listing, or a lookup of an  *)
(* unknown name) caches the name as refused, with a `subvolumes` row: the  *)
(* subvolume's identity and its root's attributes as the probe read them  *)
(* (cache::SetRefused). Writes inside a subvolume never pass through dcfs *)
(* (it refuses them; the administrator's bind of the subvolume carries    *)
(* them), so the row's attributes go stale. dcfs therefore pins the root  *)
(* of each stub it hands out (DirCacheFS::PinnedRootStat): an O_PATH      *)
(* descriptor opened by the row's name and checked against the row's      *)
(* identity (backing::PinBoundary) at the first entry or attribute reply, *)
(* kept until the kernel's last FORGET of the nodeid, and dropped at       *)
(* DESTROY or a crash, or once the subvolume has no row (a listing found  *)
(* it gone). The pin is the same inode the writes reach, which the kernel *)
(* keeps in memory, so every reply's attributes are an fstat of it.       *)
(*                                                                         *)
(* Invariants (the PROPERTIES section): every reply carries the current   *)
(* attributes of the subvolume its nodeid stands for (AttrsLive); a pin   *)
(* exists only while the kernel holds the nodeid (PinsOnlyWhileHeld); no  *)
(* reply answers for a subvolume whose row a listing dropped              *)
(* (UnlistedNotServed); no reply carries a deleted subvolume's           *)
(* attributes (DeadNotServed).                                            *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - A subvolume is its own nodeid: its tree id is not handed out again  *)
(*    while dcfs's clone keeps the superblock mounted (lifetime.tla's     *)
(*    NodeidStable), and its generation is ident.tla's.                   *)
(*  - A root's attributes are a version, which a write inside it advances *)
(*    (Write, running or not). A deleted subvolume's root is not written  *)
(*    to again, and a descriptor held on it still fstats                  *)
(*    (kernel_facts_btrfs_subvol_test's B7).                              *)
(*  - A probe may come at any time (Probe): when a listing runs is        *)
(*    dcfs.tla's business, and more probes only add behaviours.           *)
(*  - Each request is one step; dcfs serves one at a time. The kernel's   *)
(*    lookups are counted exactly (lifetime.tla's LookupsExact).          *)
(*  - A pin's open that finds the name gone or holding another object is  *)
(*    ESTALE, and the code then marks the name unknown so that the        *)
(*    kernel's retry probes it: here that probe is a Probe step.          *)
(*  - The residue russ accepted (2026-12-15): a pin of a deleted           *)
(*    subvolume that no request touches stays until the kernel's last     *)
(*    FORGET or a listing that drops its row, its space allocated until   *)
(*    then, as for any process holding that directory open.               *)
(*  - A snapshot's placeholder is not pinned: btrfs makes it anew at each *)
(*    lookup that finds no dentry of it, from its parent and the time     *)
(*    then, and dcfs makes it the same way at each LOOKUP of its name,    *)
(*    keeping it in memory until the kernel forgets the nodeid            *)
(*    (DirCacheFS::PlaceholderAttr; russ, 2026-12-16). A bounded          *)
(*    simplification, not modelled: a walk of a name the kernel holds     *)
(*    makes a new one where btrfs finds the held one, and a descriptor    *)
(*    held on it then follows the newest lookup's instance.               *)
(*  - A subvolume moved behind dcfs's back, a snapshot's placeholder and  *)
(*    nested subvolumes are not modelled.                                  *)
(*                                                                         *)
(* The Bug* constants put back the code before slice S5d, or a change the *)
(* properties must catch; every real configuration sets them FALSE.       *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    SubNames,      \* the names subvolumes may be at, 1..k: name m holds a
                   \* subvolume of its own at the start
    Subvols,       \* the subvolumes that may be made (each its own uuid)
    MaxWrites,     \* bound on the writes inside each subvolume
    MaxLookups,    \* bound on the kernel's lookup count of a nodeid
    MaxStops,      \* bound on DESTROYs and crashes
    BugAttrsFromRow,       \* replies carry the row's attributes (no pin)
    BugPinKeptAfterForget, \* the last FORGET leaves the pin open
    BugPinWithoutRow,      \* a pin answers after its row is gone
    BugNoSettle,           \* a reply that hands the kernel no lookup
                           \* keeps the pin it took
    BugNoLivenessCheck     \* a pin answers with no check that its root
                           \* lives (the code before russ's "Check on
                           \* each stat", 2026-12-15)

None == "none"

ASSUME /\ SubNames = 1..Cardinality(SubNames)
       /\ Cardinality(SubNames) <= Cardinality(Subvols)

\* The subvolumes at the start, one per name.
InitAt == CHOOSE f \in [SubNames -> Subvols] :
              \A m, n \in SubNames : f[m] = f[n] => m = n

\* A name's `subvolumes` row: the subvolume and the attributes its probe
\* read; NoRow while the name is not cached as refused.
NoRow == [s |-> None, a |-> 0]

VARIABLES
    at,       \* at[m]: the subvolume at name m on the backing, or None
    life,     \* life[s]: "unborn", "alive" or "dead" (deleted)
    attrs,    \* attrs[s]: the current attributes of s's root (a version)
    row,      \* row[m]: name m's subvolumes row (the database), or NoRow
    k,        \* k[s]: the kernel's lookups of s's nodeid
    pin,      \* pin[s]: dcfs holds a pin on s's root (DirCacheFS::pins_)
    run,      \* "up" or "down" (after a DESTROY or a crash)
    stops,    \* DESTROYs and crashes so far (for the bound)
    stale,    \* a reply carried attributes that were not current (history)
    unlisted, \* a reply answered for a subvolume with no row (history)
    dead      \* a reply carried a deleted subvolume's attributes (history)

vars == <<at, life, attrs, row, k, pin, run, stops, stale, unlisted, dead>>

TypeOK ==
    /\ at \in [SubNames -> Subvols \cup {None}]
    /\ life \in [Subvols -> {"unborn", "alive", "dead"}]
    /\ attrs \in [Subvols -> 0..MaxWrites]
    /\ row \in [SubNames -> [s : Subvols \cup {None}, a : 0..MaxWrites]]
    /\ k \in [Subvols -> 0..MaxLookups]
    /\ pin \in [Subvols -> BOOLEAN]
    /\ run \in {"up", "down"}
    /\ stops \in 0..MaxStops
    /\ stale \in BOOLEAN /\ unlisted \in BOOLEAN /\ dead \in BOOLEAN

Init ==
    /\ at = InitAt
    /\ life = [s \in Subvols |->
                 IF \E m \in SubNames : InitAt[m] = s THEN "alive"
                 ELSE "unborn"]
    /\ attrs = [s \in Subvols |-> 0]
    /\ row = [m \in SubNames |-> NoRow]
    /\ k = [s \in Subvols |-> 0]
    /\ pin = [s \in Subvols |-> FALSE]
    /\ run = "up"
    /\ stops = 0
    /\ stale = FALSE /\ unlisted = FALSE /\ dead = FALSE

Up == run = "up"

\* Subvolume s has a row (cache::GetSubvolume finds one for its nodeid).
Listed(s) == \E m \in SubNames : row[m].s = s

-----------------------------------------------------------------------------
(* Replies.                                                                *)

\* A reply for s's nodeid carries attributes v (the history variables).
Served(s, v) ==
    /\ stale' = (stale \/ v # attrs[s])
    /\ unlisted' = (unlisted \/ ~Listed(s))
    /\ dead' = (dead \/ life[s] = "dead")

\* A pinned root is checked live before it answers (russ, 2026-12-15,
\* "Check on each stat, accept residue"): its handle reopens, from memory,
\* while the subvolume lives (backing::CheckPinLive; kernel_facts_btrfs_
\* subvol_test's DecodingAPinnedRootsHandleReadsNothingAndSeesItsEnd).
PinLive(s) == life[s] = "alive" \/ BugNoLivenessCheck

\* The attributes of a reply for s, whose row is at m, and its pin after
\* it (DirCacheFS::StubEntry, PinnedRootStat): an fstat of the pin, once
\* it is checked live; with none, the root opened by m's name, checked
\* against the row's identity and pinned. A dead pin (StaleCheck) or a
\* name that holds another object or none is ESTALE: no reply (FALSE).
\* BugAttrsFromRow: the row's attributes, nothing pinned.
StubReply(s, m) ==
    IF BugAttrsFromRow THEN Served(s, row[m].a) /\ UNCHANGED pin
    ELSE IF pin[s] THEN PinLive(s) /\ Served(s, attrs[s]) /\ UNCHANGED pin
    ELSE /\ at[m] = s
         /\ pin' = [pin EXCEPT ![s] = TRUE]
         /\ Served(s, attrs[s])

\* A probe of name m (PopulateDirectory, ResolveName: cache::SetRefused):
\* its row records what is there now; a name that holds no subvolume any
\* more loses it (schema.sql's dentries_unrefused, dentries_refused_deleted).
Probe(m) ==
    /\ Up
    /\ row' = [row EXCEPT ![m] = IF at[m] = None THEN NoRow
                                  ELSE [s |-> at[m], a |-> attrs[at[m]]]]
    /\ UNCHANGED <<at, life, attrs, k, pin, run, stops, stale, unlisted, dead>>

\* LOOKUP of name m cached as refused, or its READDIRPLUS entry: the stub
\* of its row's subvolume, handed out (ReplyEntry, Readdirplus).
Lookup(m) ==
    /\ Up /\ row[m].s # None /\ k[row[m].s] < MaxLookups
    /\ StubReply(row[m].s, m)
    /\ k' = [k EXCEPT ![row[m].s] = @ + 1]
    /\ UNCHANGED <<at, life, attrs, row, run, stops>>

\* A reply for s, whose row is at m, that hands the kernel no lookup: a
\* LOOKUP's or READDIRPLUS's reply that did not reach it (the kernel no
\* longer waited: ENOENT), or a GETATTR of a nodeid it holds no counted
\* lookup of. The pin the reply took, opened as StubReply opens it, goes
\* again (DirCacheFS::SettlePin); BugNoSettle keeps it.
Unheld(s, m) ==
    /\ Up /\ row[m].s = s /\ ~BugAttrsFromRow
    /\ IF pin[s] THEN PinLive(s) ELSE at[m] = s
    /\ pin' = [pin EXCEPT ![s] = k[s] > 0 \/ BugNoSettle]
    /\ UNCHANGED <<at, life, attrs, row, k, run, stops, stale, unlisted, dead>>
LostReply(m) == row[m].s # None /\ Unheld(row[m].s, m)
StrayGetattr(s) == k[s] = 0 /\ \E m \in SubNames : Unheld(s, m)

\* GETATTR of a stub the kernel holds (Getattr, EntryFor): ESTALE once no
\* row names it, and its pin goes. BugPinWithoutRow answers from the pin.
Getattr(s) ==
    /\ Up /\ k[s] > 0
    /\ IF Listed(s)
       THEN \E m \in SubNames : row[m].s = s /\ StubReply(s, m)
       ELSE IF BugPinWithoutRow /\ pin[s]
       THEN Served(s, attrs[s]) /\ UNCHANGED pin
       ELSE /\ pin' = [pin EXCEPT ![s] = FALSE]
            /\ UNCHANGED <<stale, unlisted, dead>>
    /\ UNCHANGED <<at, life, attrs, row, k, run, stops>>

\* A request on a stub (a LOOKUP, a READDIRPLUS entry, a GETATTR) whose
\* pinned root's check finds it dead: the pin goes, the name is marked
\* unknown, and the reply is ESTALE (a READDIRPLUS lists the name plainly),
\* as the backing answers for a name that holds nothing now.
\* Accepted residue (russ, 2026-12-15): a pin of a deleted subvolume that
\* no request touches stays until the kernel's last FORGET or a listing
\* that drops its row, and keeps its space allocated until then, as any
\* process holding the directory open would.
StaleCheck(s) ==
    /\ Up /\ pin[s] /\ ~PinLive(s) /\ (k[s] > 0 \/ Listed(s))
    /\ pin' = [pin EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<at, life, attrs, row, k, run, stops, stale, unlisted, dead>>

\* FORGET of n lookups (Forget, ForgetMulti): the last one drops the pin.
Forget(s, n) ==
    /\ Up /\ 1 <= n /\ n <= k[s]
    /\ k' = [k EXCEPT ![s] = @ - n]
    /\ pin' = [pin EXCEPT ![s] = @ /\ (n < k[s] \/ BugPinKeptAfterForget)]
    /\ UNCHANGED <<at, life, attrs, row, run, stops, stale, unlisted, dead>>

\* DESTROY, or a crash: the kernel lets go of every nodeid, and dcfs's
\* memory goes with its pins (Destroy clears pins_); the rows stay.
Stop ==
    /\ Up /\ stops < MaxStops
    /\ run' = "down" /\ stops' = stops + 1
    /\ k' = [s \in Subvols |-> 0]
    /\ pin' = [s \in Subvols |-> FALSE]
    /\ UNCHANGED <<at, life, attrs, row, stale, unlisted, dead>>

Start ==
    /\ run = "down" /\ run' = "up"
    /\ UNCHANGED <<at, life, attrs, row, k, pin, stops, stale, unlisted, dead>>

-----------------------------------------------------------------------------
(* The host, running or not.                                               *)

\* A write inside a live subvolume (through the administrator's bind, or
\* the host's own path) changes its root's attributes.
Write(s) ==
    /\ life[s] = "alive" /\ attrs[s] < MaxWrites
    /\ attrs' = [attrs EXCEPT ![s] = @ + 1]
    /\ UNCHANGED <<at, life, row, k, pin, run, stops, stale, unlisted, dead>>

\* btrfs subvolume delete of the subvolume at m.
Delete(m) ==
    /\ at[m] # None
    /\ at' = [at EXCEPT ![m] = None]
    /\ life' = [life EXCEPT ![at[m]] = "dead"]
    /\ UNCHANGED <<attrs, row, k, pin, run, stops, stale, unlisted, dead>>

\* btrfs subvolume create at a free name m: a new subvolume.
Make(m) ==
    /\ at[m] = None /\ \E s \in Subvols : life[s] = "unborn"
    /\ LET s == CHOOSE s \in Subvols : life[s] = "unborn" IN
       /\ at' = [at EXCEPT ![m] = s]
       /\ life' = [life EXCEPT ![s] = "alive"]
    /\ UNCHANGED <<attrs, row, k, pin, run, stops, stale, unlisted, dead>>

-----------------------------------------------------------------------------

Next ==
    \/ \E m \in SubNames : Probe(m) \/ Lookup(m) \/ LostReply(m)
                           \/ Delete(m) \/ Make(m)
    \/ \E s \in Subvols : Getattr(s) \/ StrayGetattr(s) \/ StaleCheck(s)
                          \/ Write(s)
    \/ \E s \in Subvols, n \in 1..MaxLookups : Forget(s, n)
    \/ Stop \/ Start

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties.                                                             *)

\* Every reply carries the current attributes of the subvolume its nodeid
\* stands for: a write inside it is seen at the next reply.
AttrsLive == ~stale

\* A pin exists only while the kernel holds the nodeid: at most one per
\* stub the kernel holds, and none after DESTROY or a crash.
PinsOnlyWhileHeld == \A s \in Subvols : pin[s] => k[s] > 0

\* Once a listing found a subvolume gone (its row dropped), no reply
\* answers for it: the kernel's references to it get ESTALE.
UnlistedNotServed == ~unlisted

\* No reply carries the attributes of a deleted subvolume: once deleted,
\* the next request on its stub is answered as the backing answers.
DeadNotServed == ~dead

=============================================================================
