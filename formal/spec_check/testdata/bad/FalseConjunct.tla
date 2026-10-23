---- MODULE FalseConjunct ----
\* A conjunction inside a value is not a conjunction of actions, and Off,
\* whose body is FALSE, is not a step that is never taken there.
VARIABLES b, y
Off == FALSE
Init == b = TRUE /\ y = 0
Next == b' = (Off /\ b)
Spec == Init /\ [][Next]_<<b, y>>
====
