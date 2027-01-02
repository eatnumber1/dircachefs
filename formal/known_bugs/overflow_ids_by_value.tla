\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE overflow_ids_by_value ------------------------
(***************************************************************************)
(* Known bug: a record asks whether the cache goes by the ids that it went *)
(* by as the read began. They may have been followed there and back.       *)
(***************************************************************************)
EXTENDS overflow_ids
=============================================================================
