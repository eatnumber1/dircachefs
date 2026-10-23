---- MODULE ConstantsInstance ----
EXTENDS Naturals
CONSTANT K
INSTANCE ConstantsInner
VARIABLE x
Init == x = Twice
Next == x' = x
Spec == Init /\ [][Next]_x
====
