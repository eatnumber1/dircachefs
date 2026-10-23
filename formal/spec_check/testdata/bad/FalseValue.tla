---- MODULE FalseValue ----
\* FALSE as the value a variable takes is not a step that is never taken:
\* y is left out of the frame.
VARIABLES b, y
Init == b = TRUE /\ y = 0
Next == b' = FALSE
Spec == Init /\ [][Next]_<<b, y>>
====
