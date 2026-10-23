---- MODULE ReplacedNext ----
\* The configuration replaces Next, which is complete, by Partial, which
\* leaves y out: Partial is what TLC runs.
VARIABLES x, y
Init == x = 0 /\ y = 0
Next == x' = 1 /\ y' = y
Partial == x' = 2
====
