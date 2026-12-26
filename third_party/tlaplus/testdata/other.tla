---------------------------- MODULE fixture ----------------------------
(* A fixture of tlc_classes_test.bzl: only Bazel's analysis reads it,   *)
(* no TLC run checks it.                                               *)
EXTENDS Naturals

VARIABLES x, log

Init == x = 0 /\ log = 0

Inc ==
    /\ x < 3
    /\ x' = x + 1
    /\ log' = x

Idle ==
    /\ x = 3
    /\ UNCHANGED <<x, log>>

Next == Inc \/ Idle

Bounded == x <= 3
Logged == log <= 3

Spec == Init /\ [][Next]_<<x, log>>
=============================================================================
