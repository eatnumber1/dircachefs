\* SPDX-License-Identifier: MIT
------------------------ MODULE MCforemanInboxTrace ------------------------
EXTENDS ForemanInboxTrace
(***************************************************************************)
(* Synthetic traces of the inbox, written by hand, not emitted by code.    *)
(* Drain: "a" starts the drainer; "b" lands while the drainer holds the    *)
(* lock and returns at once; a second message of "a" lands after the       *)
(* drainer's last listing, and the re-check after the release drains it.   *)
(* CrashRedelivery: the drainer dies between the read and the ack, and its *)
(* turn is killed with it; the lock is free at once, and a sweep takes it  *)
(* and reads a's message again, told that it may repeat; "b" lands while   *)
(* the sweep's drainer holds the lock, returns busy, and is read next.     *)
(* BusyRetry: after the release, "b" gets the lock and starts a drainer    *)
(* before the released drainer's second listing, which finds b's message;  *)
(* its retry finds the lock held and returns, and b's drainer reads it.    *)
(* AckAfterTurn (rejected): today's order, the delete after the turn       *)
(* ended.                                                                  *)
(***************************************************************************)
TraceCount == [s \in {"a", "b"} |-> IF s = "a" THEN 2 ELSE 1]
Drain == <<
    <<"begin", "a", 0>>, <<"pick", "a", 1>>, <<"link", "a", 1>>,
    <<"trylock", "a", "got">>, <<"spawn", "a", 1>>,
    <<"list", 1, 1>>, <<"read", 1, 1>>, <<"ack", 1, 1>>,
    <<"clear", 1, 0>>,
    <<"begin", "b", 0>>, <<"pick", "b", 1>>, <<"link", "b", 1>>,
    <<"trylock", "b", "busy">>,
    <<"turn_end", 1, 0>>, <<"wait", 1, 0>>,
    <<"list", 1, 1>>, <<"read", 1, 1>>, <<"ack", 1, 1>>,
    <<"clear", 1, 0>>, <<"turn_end", 1, 0>>, <<"wait", 1, 0>>,
    <<"list", 1, 0>>,
    <<"begin", "a", 0>>, <<"pick", "a", 1>>, <<"link", "a", 1>>,
    <<"trylock", "a", "busy">>,
    <<"release", 1, 0>>, <<"recheck", 0, 1>>, <<"retry", 1, "got">>,
    <<"list", 1, 1>>, <<"read", 1, 1>>, <<"ack", 1, 1>>,
    <<"clear", 1, 0>>, <<"turn_end", 1, 0>>, <<"wait", 1, 0>>,
    <<"list", 1, 0>>, <<"release", 1, 0>>, <<"recheck", 0, 0>>
>>
CrashRedelivery == <<
    <<"begin", "a", 0>>, <<"pick", "a", 1>>, <<"link", "a", 1>>,
    <<"trylock", "a", "got">>, <<"spawn", "a", 1>>,
    <<"list", 1, 1>>, <<"read", 1, 1>>,
    <<"crash_drainer", 1, 0>>,
    <<"redrive", 1, 0>>, <<"list", 1, 1>>, <<"read", 1, 1>>,
    <<"begin", "b", 0>>, <<"pick", "b", 2>>, <<"link", "b", 2>>,
    <<"trylock", "b", "busy">>,
    <<"ack", 1, 1>>, <<"clear", 1, 0>>, <<"turn_end", 1, 0>>,
    <<"wait", 1, 0>>,
    <<"list", 1, 1>>, <<"read", 1, 1>>, <<"ack", 1, 2>>, <<"clear", 1, 0>>,
    <<"turn_end", 1, 0>>, <<"wait", 1, 0>>,
    <<"list", 1, 0>>, <<"release", 1, 0>>, <<"recheck", 0, 0>>
>>
BusyRetry == <<
    <<"begin", "a", 0>>, <<"pick", "a", 1>>, <<"link", "a", 1>>,
    <<"trylock", "a", "got">>, <<"spawn", "a", 1>>,
    <<"list", 1, 1>>, <<"read", 1, 1>>, <<"ack", 1, 1>>,
    <<"clear", 1, 0>>, <<"turn_end", 1, 0>>, <<"wait", 1, 0>>,
    <<"list", 1, 0>>, <<"release", 1, 0>>,
    <<"begin", "b", 0>>, <<"pick", "b", 1>>, <<"link", "b", 1>>,
    <<"trylock", "b", "got">>, <<"spawn", "b", 1>>,
    <<"recheck", 0, 1>>, <<"retry", 0, "busy">>,
    <<"list", 1, 1>>, <<"read", 1, 1>>, <<"ack", 1, 1>>,
    <<"clear", 1, 0>>, <<"turn_end", 1, 0>>, <<"wait", 1, 0>>,
    <<"list", 1, 0>>, <<"release", 1, 0>>, <<"recheck", 0, 0>>
>>
AckAfterTurn == <<
    <<"begin", "a", 0>>, <<"pick", "a", 1>>, <<"link", "a", 1>>,
    <<"trylock", "a", "got">>, <<"spawn", "a", 1>>,
    <<"list", 1, 1>>, <<"read", 1, 1>>, <<"turn_end", 1, 0>>,
    <<"wait", 1, 0>>, <<"ack", 1, 1>>
>>
=============================================================================
