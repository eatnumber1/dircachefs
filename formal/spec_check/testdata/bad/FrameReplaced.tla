---- MODULE FrameReplaced ----
VARIABLES x, y
Init == x = 0 /\ y = 0
Step == x' = 1 /\ y' = y
Hook == x' = 2 /\ y' = y
Partial == x' = 3
Next == Step \/ Hook
Spec == Init /\ [][Next]_<<x, y>>
====
