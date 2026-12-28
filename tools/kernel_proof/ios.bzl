# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""pread, pwrite and pwritev2: the kernel's code of them, and the runs of their
proof.

harness_io_calls.cc says what is proved.
"""

load(
    ":kernel_bitcode.bzl",
    "DESCRIPTOR_EDITS",
    "OPERAND_REWRITE",
    "POISON_REWRITE",
    "SWAP_EDIT",
    "kernel_bitcode",
)
load(":proofs.bzl", "stand_in_canary", "stand_in_proof")

_SOURCES = [
    "fs/file",
    "fs/read_write",
    "init/init_task",
    "lib/atomic64",
    "lib/iov_iter",
    "arch/lkl/kernel/irq",
    "arch/lkl/kernel/threads",
    "arch/lkl/lib/string",
]

def io_kernel(name, tarball, patch, plant = None):
    """kernel_bitcode of the reads and writes."""
    kernel_bitcode(
        name = name,
        edits = [SWAP_EDIT] + DESCRIPTOR_EDITS,
        glue = "io_glue",
        glue_in = "fs",
        patch = patch,
        plant = plant,
        rewrite = " -e '%s' -e '%s'" % (OPERAND_REWRITE, POISON_REWRITE),
        sources = _SOURCES,
        tarball = tarball,
    )

# As xattrs.bzl's.
_STRATEGY = "always-merge"

_CONFIG = "hash_consing.conf"

_WRITES = ["moved", "refused", "synced"]

# Each run's harness defines, and the ends that it has.
_RUNS = {
    "pread": (["CALL=kPread", "END_FLAGS=0"], ["moved", "refused"]),
    "pwrite": (["CALL=kPwrite", "END_FLAGS=0"], _WRITES),
    "pwritev2": (["CALL=kPwritev2", "END_FLAGS=0"], _WRITES),
    "pwritev2_append": (["CALL=kPwritev2", "END_FLAGS=RWF_APPEND"], _WRITES),
    "pwritev2_noappend": (
        ["CALL=kPwritev2", "END_FLAGS=RWF_NOAPPEND"],
        _WRITES,
    ),
    "pwritev2_both": (
        ["CALL=kPwritev2", "'END_FLAGS=(RWF_APPEND | RWF_NOAPPEND)'"],
        ["refused"],
    ),
}

def io_proofs(name, kernel, vacuity):
    """`NAME_RUN_proof_test` for each run, over `kernel`.

    With `vacuity`, also the `NAME_RUN_vacuity_END_test` of each.
    """
    for run, (defines, reached) in _RUNS.items():
        stand_in_proof(
            name = "%s_%s" % (name, run),
            calls = "io_calls",
            config = _CONFIG,
            defines = defines,
            kernel = kernel,
            reached = reached if vacuity else [],
            strategy = _STRATEGY,
        )

def io_canary(name, kernel, run, what, plant = None):
    """stand_in_canary of the run `run`."""
    stand_in_canary(
        name = name,
        calls = "io_calls",
        config = _CONFIG,
        defines = _RUNS[run][0],
        kernel = kernel,
        plant = plant,
        strategy = _STRATEGY,
        what = what,
    )
