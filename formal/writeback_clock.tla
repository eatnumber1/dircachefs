\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE writeback_clock ---------------------------
(***************************************************************************)
(* The sync timer's wait against the kernel's clocks and the disk's (row   *)
(* F3061): how long after a change may dcfs's sync point come, and always  *)
(* find the disk awake? README.md ("The timer's wait") explains it.        *)
(*                                                                         *)
(* Efficiency only. No safety property rests on a clock: writeback.tla has *)
(* the same actors with none, and every phase of them. This model says     *)
(* what only time can: whether a point wakes a sleeping disk, and whether  *)
(* it writes sooner than the kernel would. It assumes (russ, 2026-12-23:   *)
(* "we should assume some minimum spin-down timer. Let's say 60 seconds")  *)
(* that the disk sleeps no sooner than SpinDown after its last I/O; it is  *)
(* taken to sleep then.                                                    *)
(*                                                                         *)
(* Time runs in ticks (5 s with the defaults). The kernel's two periodic   *)
(* actors have every phase: their first ticks are free in Init.            *)
(*  - The flusher wakes every Period (vm.dirty_writeback_centisecs) and    *)
(*    starts the write of every file whose data is at least Expiry old     *)
(*    (vm.dirty_expire_centisecs; fs/fs-writeback.c:wb_writeback, for_      *)
(*    kupdate, Linux v6.18). A write ends within WriteTime ticks (the      *)
(*    bound this model takes; a slower one keeps the disk awake).          *)
(*  - The filesystem commits every CommitEvery (ext4's and btrfs's         *)
(*    commit=, xfs's fs.xfs.xfssyncd_centisecs), if it holds anything.     *)
(*  - Above the high-water mark (vm.dirty_background_ratio) any file's     *)
(*    data may be written at any tick.                                     *)
(* A change is of a file's data (it is in the filesystem's transaction     *)
(* once written) or metadata alone (at once). A change makes no I/O.       *)
(*                                                                         *)
(* dcfs's timer is due when the oldest row's change is Wait old, and the   *)
(* point comes in that tick, before or after the kernel's steps of it. It  *)
(* covers the rows at least Expiry and a Period old, leaves the younger    *)
(* ones and is then due for the oldest of those. It sends I/O if one of the rows it    *)
(* covers is not durable yet, or always (SendsAlways: a cache flush, or a  *)
(* filesystem dcfs knows nothing of). A late daemon is a longer Wait.      *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

\* Apalache reads the types ("@type"), TLC does not (README.md, "The proofs by
\* induction").
CONSTANTS
    \* @type: Set(Int);
    Expiries,     \* the values Expiry may take, in ticks
    \* @type: Int;
    Period,
    \* @type: Int;
    CommitEvery,
    \* @type: Int;
    WriteTime,
    \* @type: Int;
    SpinDown,
    \* @type: Bool;
    SendsAlways,  \* a point sends I/O though nothing is left to write
    \* @type: Int;
    Margin,       \* what the wait adds to the kernel's sum
    \* @type: Int;
    MostWait,     \* the wait's cap (0: none)
    \* @type: Int;
    Changes       \* changes in a behaviour, each at any tick

ASSUME /\ Expiries \subseteq Nat \ {0} /\ Expiries # {}
       /\ {Period, CommitEvery, SpinDown} \subseteq Nat \ {0}
       /\ {WriteTime, Margin, MostWait, Changes} \subseteq Nat
       /\ SendsAlways \in BOOLEAN

VARIABLES
    \* @type: Int;
    expiry,       \* the setting, which an administrator may change
    \* @type: Set($c);
    ch,           \* the changes with a row: age, how far the kernel has got,
                  \* how long its write has run
    \* @type: Int;
    left,         \* changes still to come
    \* @type: Int;
    flusher,      \* ticks to its next wakeup
    \* @type: Int;
    commit,       \* ticks to the next commit
    \* @type: Set(Str);
    ran,          \* which of the two has run in this tick
    \* @type: Int;
    quiet,        \* ticks since the disk's last I/O (SpinDown: asleep)
    \* @type: Bool;
    woke,         \* a point's I/O found the disk asleep (history)
    \* @type: Bool;
    early         \* a point covered a change before the kernel's own write
                  \* of it was due (history)

vars == <<expiry, ch, left, flusher, commit, ran, quiet, woke, early>>

\* @typeAlias: c = {age: Int, st: Str, for: Int};
Max(S) == CHOOSE x \in S : \A y \in S : y <= x
MaxExpiry == Max(Expiries)
\* The wait: the kernel's expiry, a flusher's period and a commit's, and a
\* margin; at most MostWait.
Sum(e) == e + Period + CommitEvery + Margin
Wait(e) == IF MostWait # 0 /\ MostWait < Sum(e) THEN MostWait ELSE Sum(e)
\* Ages past every threshold are one.
Oldest == Sum(MaxExpiry) + 1

States == {"dirty", "writing", "trans", "durable"}
TypeOK ==
    /\ expiry \in Expiries /\ left \in 0..Changes
    /\ \A c \in ch : /\ c.age \in 0..Oldest /\ c.st \in States
                     /\ c.for \in 0..WriteTime
    /\ flusher \in 0..(Period - 1) /\ commit \in 0..(CommitEvery - 1)
    /\ ran \subseteq {"flusher", "commit"} /\ quiet \in 0..SpinDown
    /\ woke \in BOOLEAN /\ early \in BOOLEAN

DoesIO == quiet' = 0
\* @type: Bool;
Kernel == UNCHANGED <<expiry, left, flusher, commit, woke, early>>

\* (`ch` is a set: two changes of the same age and state are one.)
Change ==
    /\ left > 0 /\ left' = left - 1
    /\ \E s \in {"dirty", "trans"} :
         ch' = ch \cup {[age |-> 0, st |-> s, for |-> 0]}
    /\ UNCHANGED <<expiry, flusher, commit, ran, quiet, woke, early>>

\* @type: ($c) => $c;
Starts(c) == [c EXCEPT !.st = "writing"]
Flusher ==
    /\ flusher = 0 /\ "flusher" \notin ran /\ ran' = ran \cup {"flusher"}
    /\ LET old == {c \in ch : c.st = "dirty" /\ c.age >= expiry} IN
       /\ ch' = (ch \ old) \cup {Starts(c) : c \in old}
       /\ quiet' = IF old = {} THEN quiet ELSE 0
    /\ Kernel
HighWater ==
    /\ \E c \in ch : c.st = "dirty" /\ ch' = (ch \ {c}) \cup {Starts(c)}
    /\ DoesIO /\ Kernel /\ UNCHANGED ran
WriteEnds ==
    /\ \E c \in ch :
         c.st = "writing"
         /\ ch' = (ch \ {c}) \cup {[c EXCEPT !.st = "trans", !.for = 0]}
    /\ DoesIO /\ Kernel /\ UNCHANGED ran
\* @type: ($c) => $c;
Committed(c) == IF c.st = "trans" THEN [c EXCEPT !.st = "durable"] ELSE c
Commit ==
    /\ commit = 0 /\ "commit" \notin ran /\ ran' = ran \cup {"commit"}
    /\ ch' = {Committed(c) : c \in ch}
    /\ quiet' = IF \E c \in ch : c.st = "trans" THEN 0 ELSE quiet
    /\ Kernel

Settings ==
    /\ expiry' \in Expiries \ {expiry}
    /\ UNCHANGED <<ch, left, flusher, commit, ran, quiet, woke, early>>

\* The point: due for the oldest row.
Due == \E c \in ch : c.age >= Wait(expiry)
\* The rows old enough: the kernel writes a file at its first wakeup once it
\* is Expiry old, up to a period later. known_bugs/writeback_clock_young
\* takes the expiry alone.
OldEnough == expiry + Period
\* @type: ($c) => Bool;
Covers(c) == c.age >= OldEnough \/ c.age >= Wait(expiry)
Point ==
    /\ Due
    /\ LET rows == {c \in ch : Covers(c)}
           io == SendsAlways \/ \E c \in rows : c.st # "durable"
       IN /\ ch' = (ch \ rows)
          /\ quiet' = IF io THEN 0 ELSE quiet
          /\ woke' = (woke \/ (io /\ quiet = SpinDown))
          /\ early' = (early \/ \E c \in rows : c.age < expiry + Period)
    /\ UNCHANGED <<expiry, left, flusher, commit, ran>>

\* A tick ends once the kernel's timers of it have run, the point due in it
\* has, and no write has lasted longer than WriteTime.
Next1(n, every) == IF n = 0 THEN every - 1 ELSE n - 1
\* @type: ($c) => $c;
Older(c) == [c EXCEPT !.age = IF @ < Oldest THEN @ + 1 ELSE @,
                      !.for = IF c.st = "writing" THEN @ + 1 ELSE @]
Tick ==
    /\ flusher = 0 => "flusher" \in ran
    /\ commit = 0 => "commit" \in ran
    /\ ~Due /\ \A c \in ch : c.st = "writing" => c.for < WriteTime
    /\ ch' = {Older(c) : c \in ch}
    /\ flusher' = Next1(flusher, Period) /\ commit' = Next1(commit, CommitEvery)
    /\ ran' = {}
    /\ quiet' = IF \E c \in ch : c.st = "writing" THEN 0
                ELSE IF quiet < SpinDown THEN quiet + 1 ELSE quiet
    /\ UNCHANGED <<expiry, left, woke, early>>

Init ==
    /\ expiry \in Expiries /\ ch = {} /\ left = Changes
    /\ flusher \in 0..(Period - 1) /\ commit \in 0..(CommitEvery - 1)
    /\ ran = {} /\ quiet = SpinDown /\ woke = FALSE /\ early = FALSE

Next ==
    \/ Change \/ Flusher \/ HighWater \/ WriteEnds \/ Commit \/ Settings
    \/ Point \/ Tick

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
\* Every I/O of a point finds the disk awake.
NeverWakes == ~woke
\* No point covers a change before the kernel's own write of it was due: its
\* expiry and one flusher period (docs/rules/design/dirty-row-no-sooner.md).
NotSooner == ~early
=============================================================================
