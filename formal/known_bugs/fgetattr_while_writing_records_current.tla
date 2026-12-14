\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------- MODULE fgetattr_while_writing_records_current ---------------
(***************************************************************************)
(* Not the code: a getattr of F while F is open for writing records what   *)
(* its read of the shared descriptor saw as current (the rule              *)
(* backing::WriteAttrs keeps, that an inode of Context::open_for_write     *)
(* stays unknown, bypassed).                                               *)
(*                                                                         *)
(* Put in by WritingFill <- WritingFillRecords, with the kernel's reads    *)
(* left out (FRead <- NoRead), so that the write is what moves F's         *)
(* attributes. Expected:                                                   *)
(* ServedFromCacheIsCurrent is violated: F opened for writing, a getattr   *)
(* records its attributes, the kernel writes through passthrough, and the  *)
(* next getattr is served the attributes from before the write.            *)
(***************************************************************************)
EXTENDS MC

WritingFillRecords(r) ==
    /\ Commit([dbCur EXCEPT !.fValid = ~r.rdBad,
                            !.fAttr = IF r.rdBad THEN 0 ELSE r.rdVer,
                            !.fattrBad = FALSE], FALSE)
    /\ UNCHANGED fm

NoRead == FALSE
=============================================================================
