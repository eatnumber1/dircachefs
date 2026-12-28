# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls that write out: the kernel's code of them, and the runs of their
proof.

harness_sync_calls.cc says what is proved.
"""

load(
    ":kernel_bitcode.bzl",
    "DESCRIPTOR_EDITS",
    "OPERAND_REWRITE",
    "kernel_bitcode",
)
load(":proofs.bzl", "stand_in_canary", "stand_in_proof")

# The calls, the wait for a file's pages, a simple file system's fsync, and the
# records of errors.
_SOURCES = [
    "fs/file",
    "fs/libfs",
    "fs/sync",
    "init/init_task",
    "lib/atomic64",
    "lib/errseq",
    "mm/filemap",
    "arch/lkl/kernel/irq",
    "arch/lkl/kernel/threads",
    "arch/lkl/lib/string",
]

def sync_kernel(name, tarball, patch, plant = None):
    """kernel_bitcode of the calls that write out."""
    kernel_bitcode(
        name = name,
        edits = DESCRIPTOR_EDITS,
        glue = "sync_glue",
        glue_in = "fs",
        patch = patch,
        plant = plant,
        rewrite = " -e '%s'" % OPERAND_REWRITE,
        sources = _SOURCES,
        tarball = tarball,
    )

# Every step may fail in several ways, and no pointer depends on which: apart,
# the paths of one fsync had no end after ten minutes, and joined, they take
# two.
_STRATEGY = "always-merge"

# Each run's call, and the ends that it has.
_WAITS = ["done", "told", "refused", "failed-write"]
_RUNS = {
    "fsync": ("kFsync", _WAITS),
    "fdatasync": ("kFdatasync", _WAITS),
    "syncfs": ("kSyncfs", _WAITS),
    "sync_file_range": ("kSyncFileRange", _WAITS),
    "a_late_write": ("kWriteFails", ["done", "failed-write"]),
    "an_open": ("kOpens", ["done"]),
}

def sync_proofs(name, kernel, vacuity):
    """`NAME_RUN_proof_test` for each run, over `kernel`.

    With `vacuity`, also the `NAME_RUN_vacuity_END_test` of each.
    """
    for run, (call, reached) in _RUNS.items():
        stand_in_proof(
            name = "%s_%s" % (name, run),
            calls = "sync_calls",
            defines = ["CALL=" + call],
            kernel = kernel,
            reached = reached if vacuity else [],
            strategy = _STRATEGY,
        )

def sync_canary(name, kernel, run, what, plant = None):
    """stand_in_canary of the run `run`."""
    stand_in_canary(
        name = name,
        calls = "sync_calls",
        defines = ["CALL=" + _RUNS[run][0]],
        kernel = kernel,
        plant = plant,
        strategy = _STRATEGY,
        what = what,
    )
