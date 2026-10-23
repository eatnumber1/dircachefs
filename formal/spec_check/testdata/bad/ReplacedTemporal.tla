---- MODULE ReplacedTemporal ----
\* The temporal formula Spec names is replaced by one whose action leaves y
\* out.
VARIABLES x, y
vars == <<x, y>>
Init == x = 0 /\ y = 0
Next == x' = 1 /\ y' = y
Partial == x' = 2
Whole == [][Next]_vars
Broken == [][Partial]_vars
Spec == Init /\ Whole
====
