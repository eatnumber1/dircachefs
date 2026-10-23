---- MODULE ConstantsUnassigned ----
CONSTANTS A, B
VARIABLE x
Init == x = A
Next == x' = B
Spec == Init /\ [][Next]_x
====
