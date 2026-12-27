\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE listing_reopen ----------------------------
(***************************************************************************)
(* A reader that opens the directory again between two parts, and goes on  *)
(* from its offset (listing.tla; F3253). nfsd does, for each request of an *)
(* NFS client: what dcfs keeps with an open directory, and so a reading    *)
(* for the reader alone and its error, is gone then, and the rows are what *)
(* is left. By the end it was given every name that was there all the time,*)
(* and a lost name may be given again from the rows.                       *)
(***************************************************************************)
EXTENDS listing

OpenedAgain ==
    /\ reader = "on" /\ alone # "no"
    /\ alone' = "no" /\ seen' = {} /\ ever' = ever \cup lost
    /\ UNCHANGED <<there, rowv, fillv, reader, off, given, always, changes,
                   forgets>>
ReopenSpec == Init /\ [][Next \/ OpenedAgain]_vars
=============================================================================
