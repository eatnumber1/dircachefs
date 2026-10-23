---- MODULE FrameRecursive ----
EXTENDS Naturals
VARIABLES x, y
Init == x = 0 /\ y = 0
RECURSIVE Loop(_)
Loop(n) == IF n = 0 THEN x' = 0 /\ y' = 0 ELSE Loop(n - 1)
Next == Loop(2)
Spec == Init /\ [][Next]_<<x, y>>
====
