---- MODULE ConstantsExtended ----
\* The 22.5 case: a constant of an extended module that no cfg assigns.
EXTENDS ConstantsBase
VARIABLE x
Init == x = 0
Next == x' = x
Spec == Init /\ [][Next]_x
====
