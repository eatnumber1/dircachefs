---- MODULE FrameMissing ----
EXTENDS Naturals
VARIABLES x, y
Init == x = 0 /\ y = 0
Inc == x' = x + 1 /\ UNCHANGED y
Bad == x' = 1
Next == Inc \/ Bad
Spec == Init /\ [][Next]_<<x, y>>
====
