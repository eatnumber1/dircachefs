\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE request_orders ---------------------------
(***************************************************************************)
(* Who waits for whom under the orders that requests hold over SQL and     *)
(* over a disk (docs/rules/design/coroutine-ready-rules.md, point 3), for  *)
(* when several requests run at once. None is built yet. README.md, "The   *)
(* request orders model".                                                  *)
(*                                                                         *)
(* One file, on an NFS source, and one request of each kind. A request is  *)
(* the list of what it takes and drops, in its sequence:                   *)
(*  - "exec": an exec of the file, or what may write it (F4243);           *)
(*  - "error": who asks the kernel for its write error (F4257);            *)
(*  - "hidden": changes of hidden names; stats share it (F4184, F4258);    *)
(*  - "mark": making the mark beside the database, or an open that cannot  *)
(*    be recorded (F4256);                                                 *)
(*  - "write": the cache's write lock.                                     *)
(* Who comes first is served first: a stat that comes after a change that  *)
(* waits, waits too, though another stat has the order.                    *)
(*                                                                         *)
(* A wait for a disk, or for the server, ends by itself and is no step.    *)
(* Left out: what the kernel waits for (a RENAME has the directories'      *)
(* locks), and a second file: no request holds one order for two.          *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS
    Requests,  \* those that run
    Bugs       \* the rule left out (known_bugs/request_orders_*), of:
               \*  "hidden_first": the last RELEASE takes the order of hidden
               \*    names before those of its file
               \*  "asks_again": it stats the file as who has no order does
               \*  "stat_in_stat": a stat asks again for the order it shares
               \*  "under_write": an open asks for the order of the mark with
               \*    the write lock held

Alone(l) == <<"take", l, FALSE>>
Share(l) == <<"take", l, TRUE>>
Drop(l) == <<"drop", l, FALSE>>

Write == <<Alone("write"), Drop("write")>>
\* A stat of who has no order: SettleStat may put a time back, which writes.
Stat == <<Share("hidden")>>
        \o (IF "stat_in_stat" \in Bugs
            THEN <<Share("hidden"), Drop("hidden")>> ELSE <<>>)
        \o Write \o <<Drop("hidden")>>

Script(r) ==
    CASE r = "release" ->
           \* The last one, of a writer: AttrsAtLastWriterEnd,
           \* UnheardWriteError, RecordWriteError, EndFile.
           (IF "hidden_first" \in Bugs
            THEN <<Alone("hidden"), Alone("exec"), Alone("error")>>
            ELSE <<Alone("exec"), Alone("error"), Alone("hidden")>>)
           \o (IF "asks_again" \in Bugs THEN Stat ELSE <<>>)
           \o Write \o <<Drop("error")>> \o Write
           \o <<Drop("hidden"), Drop("exec")>>
      [] r = "open" ->
           \* For writing: CountWriter's stat, the close of a descriptor that
           \* is not kept (ReopenToWrite), and a failed open's end
           \* (GiveBackFailedOpen).
           <<Alone("exec")>> \o Stat
           \o <<Alone("error")>> \o Write
           \o <<Drop("error"), Alone("hidden")>> \o Write
           \o <<Drop("hidden"), Drop("exec")>>
      [] r = "read" ->
           \* An open for reading, which cannot be recorded (HoldForReading).
           Stat
           \o (IF "under_write" \in Bugs
               THEN <<Alone("write"), Alone("mark"), Drop("mark"),
                      Drop("write")>>
               ELSE <<Alone("mark")>> \o Write \o <<Drop("mark")>>)
      [] r = "run" ->
           \* The open of an exec, which cannot be recorded either, and fails
           \* then (GiveBackFailedOpen).
           <<Alone("exec")>> \o Stat
           \o <<Alone("mark")>> \o Write \o <<Drop("mark"), Alone("hidden")>>
           \o Write \o <<Drop("hidden"), Drop("exec")>>
      [] r = "point" ->
           \* SyncPoint::Try, and Fsyncdir: the open stats (OpenNode).
           <<Alone("error")>> \o Stat \o Write \o <<Drop("error")>> \o Write
      [] r = "rename" ->
           \* Over an open file (ReplaceAt).
           <<Alone("hidden")>> \o Write \o <<Drop("hidden")>>
      [] r = "maker" ->
           \* RemakeMark.
           <<Alone("mark")>> \o Write \o <<Drop("mark")>>

Locks == {"exec", "error", "hidden", "mark", "write"}

VARIABLES
    left,   \* left[r]: what the request has still to do
    queue,  \* queue[l]: who waits for the lock, the first first
    holds   \* holds[l]: who has it, as often as it does, each with whether it
            \* shares it
vars == <<left, queue, holds>>

Init ==
    /\ left = [r \in Requests |-> Script(r)]
    /\ queue = [l \in Locks |-> <<>>]
    /\ holds = [l \in Locks |-> <<>>]

Waits(r) ==
    \E l \in Locks : \E i \in 1..Len(queue[l]) : queue[l][i] = r

Ask(r) ==
    /\ left[r] # <<>> /\ Head(left[r])[1] = "take" /\ ~Waits(r)
    /\ queue' = [queue EXCEPT ![Head(left[r])[2]] = Append(@, r)]
    /\ UNCHANGED <<left, holds>>

Get(l) ==
    /\ queue[l] # <<>>
    /\ LET r == Head(queue[l])
           shares == Head(left[r])[3]
       IN
       /\ \/ holds[l] = <<>>
          \/ shares /\ \A i \in 1..Len(holds[l]) : holds[l][i][2]
       /\ holds' = [holds EXCEPT ![l] = Append(@, <<r, shares>>)]
       /\ left' = [left EXCEPT ![r] = Tail(@)]
    /\ queue' = [queue EXCEPT ![l] = Tail(@)]

Without(held, r) ==
    LET i == CHOOSE i \in 1..Len(held) : held[i][1] = r
    IN SubSeq(held, 1, i - 1) \o SubSeq(held, i + 1, Len(held))

Let(r) ==
    /\ left[r] # <<>> /\ Head(left[r])[1] = "drop"
    /\ holds' = [holds EXCEPT ![Head(left[r])[2]] = Without(@, r)]
    /\ left' = [left EXCEPT ![r] = Tail(@)]
    /\ UNCHANGED queue

Next == (\E r \in Requests : Ask(r) \/ Let(r)) \/ \E l \in Locks : Get(l)
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ \A l \in Locks :
         /\ \A i \in 1..Len(queue[l]) : queue[l][i] \in Requests
         /\ \A i \in 1..Len(holds[l]) : holds[l][i][1] \in Requests

\* Every request ends: a wait for an order is never for ever. (Each step takes
\* a request on, so where a step can be taken until all have ended, they do.)
AllEnd == (\A r \in Requests : left[r] = <<>>) \/ ENABLED Next

\* Reached (expected to be violated): a request waits for an order that one
\* holds which waits itself.
NoChainReached ==
    \A l \in Locks :
      queue[l] = <<>> \/ \A i \in 1..Len(holds[l]) : ~Waits(holds[l][i][1])
=============================================================================
