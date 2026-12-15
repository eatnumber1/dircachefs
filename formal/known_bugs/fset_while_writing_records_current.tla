\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------- MODULE fset_while_writing_records_current --------------------
(***************************************************************************)
(* Not the code: phase 3 of a setattr, fallocate or copy_file_range of F   *)
(* (an fset) records the attributes it read as current while F is open for *)
(* writing, where every record keeps them unknown (backing::WriteAttrs,    *)
(* FAttrs). The phase 3 that commits is the one the code takes after a     *)
(* writable open (its capability forgotten, so phase 3 reads it back), and *)
(* FSetRecordsNothing is left as it is.                                    *)
(*                                                                         *)
(* Put in by FSetAttrs <- AttrsCurrent. Expected: WritableOpenUnknown is   *)
(* violated: F opened for writing, an fset's phase 3 records its           *)
(* attributes current while the kernel may still write through             *)
(* passthrough.                                                            *)
(***************************************************************************)
EXTENDS MC

AttrsCurrent(d, r) ==
    [d EXCEPT !.fValid = TRUE, !.fAttr = r.rdVer, !.fattrBad = r.rdBad]
=============================================================================
