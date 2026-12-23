# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""How an action asks a BuildBuddy executor for CPUs.

`exec_properties = {"EstimatedCPU": "16"}` alone is not honoured: the service
sizes the task from its own prediction (a test that asked for 16 got 3
cores). The service's dynamic sizing is off only when
`EstimatedComputeUnits` is set (enterprise/server/tasksize/tasksize.go,
UsesDynamicSizing), and a task then gets that many compute units, which are
CPUs plus a few (4 units gave 6 CPUs, 8 gave 10, 16 gave 19; measured
2026-12-23, docs/plan/followups/F2011.tsv). A compute unit also asks for
2.5 GB of memory unless `EstimatedMemory` is given, and the service refuses a
task of more than 32 GiB: 16 units without a memory figure are refused. So
the memory is a required argument.

Every action that asks for CPUs does it through remote_cpus
(//tools:remote_cpus_exec_properties_test fails the build graph on a rule
that sets `EstimatedCPU` without `EstimatedComputeUnits`).
"""

def remote_cpus(cpus, memory_mb):
    """The exec_properties of an action that runs `cpus` threads.

    Args:
      cpus: how many CPUs the action's parallel part can use (an action with
        one thread asks for none and leaves exec_properties out).
      memory_mb: the memory the action needs, in MB. Asked for explicitly,
        so that the service does not size it from the compute units.

    Returns:
      The dict for a rule's `exec_properties`.
    """
    return {
        "EstimatedCPU": str(cpus),
        "EstimatedComputeUnits": str(cpus),
        "EstimatedMemory": "%dMB" % memory_mb,
    }
