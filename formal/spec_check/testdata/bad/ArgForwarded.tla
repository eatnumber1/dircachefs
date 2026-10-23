---- MODULE ArgForwarded ----
\* The same through two operators: the finding names the parameter, not a
\* missing UNCHANGED.
VARIABLES x, y
Init == x = 0 /\ y = 0
Wrap(B) == B /\ y' = y
Run(A) == Wrap(A)
Next == Run(x' = 1)
Spec == Init /\ [][Next]_<<x, y>>
====
