\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE overflow_ids_kept_by_value ---------------------
(***************************************************************************)
(* Known bug: the kernel keeps an owner that was read if it is none of the *)
(* ids that are known now. It may be one that they were at the read.       *)
(***************************************************************************)
EXTENDS overflow_ids
=============================================================================
