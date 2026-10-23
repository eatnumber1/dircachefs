---- MODULE ModuleOverride ----
VARIABLE x
Init == x = 0
Next == x' = x
Other == x' = x
Spec == Init /\ [][Next]_x
====
