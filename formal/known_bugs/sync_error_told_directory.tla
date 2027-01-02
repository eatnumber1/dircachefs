\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE sync_error_told_directory ----------------------
(***************************************************************************)
(* Known bug (row F4257). Nothing keeps what asks for the error of a       *)
(* directory apart. The kernel tells it a sync point; an FSYNCDIR opens    *)
(* the directory after that and is answered 0, which dcfs hears before the *)
(* sync point's error. Nothing is noted yet, and it answers OK.            *)
(***************************************************************************)
EXTENDS sync_error_told
=============================================================================
