---- MODULE FrameBranch ----
EXTENDS Naturals
VARIABLES x, y
Init == x = 0 /\ y = 0
Act ==
    IF x = 0
    THEN x' = 1 /\ y' = 1
    ELSE x' = 2
Next == Act
Spec == Init /\ [][Next]_<<x, y>>
====
