\* SPDX-License-Identifier: MIT
-------------------- MODULE LaneRootfsMkdtempScenario --------------------
EXTENDS lane_rootfs_mkdtemp

(***************************************************************************)
(* An executed call schedule, NOT an exhaustive safety configuration.      *)
(* Bounds: two lanes/builders, two sweepers, two keys, four generations,   *)
(* two trash pathnames and three distinct container identities. All start *)
(* empty. s2 finishes one sweep, including BOTH trash removals, then starts*)
(* another while s1 still retains its first destination pathname.          *)
(* No state constraint/VIEW/symmetry, seeded orphan, or fake publication.  *)
(***************************************************************************)
WitnessLocks == [k \in Keys |-> IF k = "a" THEN 11 ELSE 12]

Acquire(a, k) == << <<"sh", a, k>>, <<"probe", a>> >>
Extract(a, t) == << <<"mkdir", a, t>>, <<"place", a>>, <<"whole", a>>,
                   <<"freeze", a>>, <<"publish", a>> >>
Sweep(a, p, c) == << <<"begin", a>>, <<"mkdtemp", a, p, c>> >>
Unlock(a) == << <<"retire_done", a>>, <<"unlock", a>> >>
RemoveEmpty(a, p) == << <<"open_trash", a, p>>, <<"rmdir", a>> >>

Calls ==
    Acquire("s1", "b") \o Extract("s1", 1) \o << <<"use", "s1">> >>
    \o Sweep("s1", "trash.P", 1)
    \o Acquire("s2", "b") \o << <<"use", "s2">> >>
    \o Sweep("s2", "trash.Q", 2)
    \o << <<"try", "s2", "a">>, <<"retire", "s2", "a">> >>
    \o Unlock("s2")
    \o RemoveEmpty("s2", "trash.P") \o RemoveEmpty("s2", "trash.Q")
    \o << <<"end", "s2">> >>
    \o Sweep("s2", "trash.P", 3)
    \o Acquire("l1", "a") \o Acquire("l2", "a")
    \o Extract("l1", 2) \o Extract("l2", 3)
    \o << <<"loser_part", "l2">>, <<"loser_empty", "l2">>,
          <<"loser_final", "l2">>, <<"use", "l1">>, <<"use", "l2">>,
          <<"release", "l1">>, <<"release", "l2">>,
          <<"try", "s2", "a">>, <<"retire", "s2", "a">> >>
    \o Unlock("s2")
    \o Acquire("l1", "a") \o Extract("l1", 4)
    \o << <<"use", "l1">>, <<"release", "l1">>,
          <<"try", "s1", "a">>, <<"retire", "s1", "a">> >>

VARIABLE call
scenarioVars == <<vars, call>>
ScenarioInit == Init /\ call = 1

Dispatch(d) ==
    CASE d[1] = "sh" -> LockSH(d[2], d[3])
      [] d[1] = "probe" -> Probe(d[2])
      [] d[1] = "mkdir" -> TmpMkdir(d[2], d[3])
      [] d[1] = "place" -> Build(d[2], "place", "whole", "partial")
      [] d[1] = "whole" -> Build(d[2], "whole", "freeze", "whole")
      [] d[1] = "freeze" -> Build(d[2], "freeze", "publish", "frozen")
      [] d[1] = "publish" -> Publish(d[2])
      [] d[1] = "loser_part" -> Build(d[2], "loser", "loser_empty", "partial")
      [] d[1] = "loser_empty" -> Build(d[2], "loser_empty", "loser_final",
                                     "empty")
      [] d[1] = "loser_final" -> LoserFinal(d[2])
      [] d[1] = "use" -> Use(d[2])
      [] d[1] = "release" -> Release(d[2])
      [] d[1] = "begin" -> BeginSweep(d[2])
      [] d[1] = "mkdtemp" -> Mkdtemp(d[2], d[3], d[4])
      [] d[1] = "try" -> TryEX(d[2], d[3])
      [] d[1] = "retire" -> Retire(d[2], d[3])
      [] d[1] = "retire_done" -> RetireDone(d[2])
      [] d[1] = "unlock" -> UnlockEX(d[2])
      [] d[1] = "open_trash" -> OpenTrash(d[2], d[3])
      [] d[1] = "rmdir" -> RmdirTrash(d[2])
      [] d[1] = "end" -> EndSweep(d[2])
      [] OTHER -> FALSE

ScenarioNext ==
    /\ call <= Len(Calls)
    /\ Dispatch(Calls[call]) /\ Next
    /\ call' = call + 1
ScenarioSpec == ScenarioInit /\ [][ScenarioNext]_scenarioVars
=============================================================================
