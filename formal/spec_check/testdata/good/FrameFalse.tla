---- MODULE FrameFalse ----
\* FrameFalse.cfg replaces Optional, which leaves y out of its frame, by a
\* step that is never enabled: MC.tla's NoCacheDurable does this to
\* CacheDurable. TLC never takes the branch, so it needs no frame.
VARIABLES x, y
Init == x = 0 /\ y = 0
Step == x' = 1 /\ y' = y
Optional == x' = 2
Disabled == FALSE
Next == Step \/ Optional
Spec == Init /\ [][Next]_<<x, y>>
====
