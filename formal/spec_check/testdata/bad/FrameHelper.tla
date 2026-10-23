---- MODULE FrameHelper ----
EXTENDS Naturals
VARIABLES x, y, z
Init == x = 0 /\ y = 0 /\ z = 0
Helper(v) == x' = v
Step == Helper(1) /\ y' = y
Next == Step
Spec == Init /\ [][Next]_<<x, y, z>>
====
