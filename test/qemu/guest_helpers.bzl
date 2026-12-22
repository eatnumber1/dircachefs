# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The rare helpers of the guests: programs of /bin that few guests run.

The boot image holds what every guest runs (guest/init and the scripts it
sources, testutil, flight_recorder, mem_sampler, kernel_oops, cost_report,
drop_caches, fhtest and dcfs). The programs below are in the archive of the
guests that name them instead, appended after the image as the guest's scripts
are (row F2007; test/qemu/README.md, "Guest memory"), so that a guest does not
unpack them into its RAM and a change to one changes only the guests that run
it. make_scripts_archive reads the guest's scripts when it builds the archive
and fails, with a fix line, when the scripts name a rare helper the guest's
entry here lacks, or when the entry names one no script does.
"""

# Each is staged at guest_bin/<name> (GUEST_BIN in BUILD.bazel).
RARE_GUEST_HELPERS = [
    "crash_states",
    "dcfs_bench",
    "fsstress",
    "fsx",
    "golden_expand",
    "memory_verdicts",
    "replay-log",
    "sibylfs_report",
]

# The rare helpers of the guest that runs each script, by script file name.
GUEST_HELPERS_OF_SCRIPT = {
    "bench_full.sh": ["dcfs_bench"],
    "bench_readdir.sh": ["dcfs_bench"],
    "bench_smoke.sh": ["dcfs_bench"],
    "bench_write.sh": ["dcfs_bench"],
    "cancel.sh": ["dcfs_bench"],
    "cancel_inventory.sh": ["dcfs_bench"],
    "destroy.sh": ["dcfs_bench"],
    "fault_recover.sh": ["dcfs_bench"],
    "idle_long.sh": ["dcfs_bench"],
    "idle_short.sh": ["dcfs_bench"],
    "memory.sh": ["dcfs_bench", "memory_verdicts"],
    "sibylfs.sh": ["sibylfs_report"],
    "sqlite_durability.sh": ["crash_states", "replay-log"],
    "stress_long.sh": ["fsstress", "fsx"],
    "stress_random.sh": ["fsstress", "fsx"],
    "stress_short.sh": ["fsstress", "fsx"],
    "syscall_traces.sh": ["golden_expand"],
}

def guest_helpers(script):
    """The sorted rare helpers of the guest that runs `script`.

    Args:
        script: the guest script's file name ("" for a binary of a systemd
            image).

    Returns:
        The names, sorted.
    """
    return sorted(GUEST_HELPERS_OF_SCRIPT.get(script, []))
