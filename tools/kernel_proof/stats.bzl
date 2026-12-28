# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""statx: the kernel's code of it, and the runs of its proof.

harness_stat_calls.cc says what is proved.
"""

load(
    ":kernel_bitcode.bzl",
    "COPY_TO_USER_EDITS",
    "DESCRIPTOR_EDITS",
    "ERROR_POINTER_EDITS",
    "GUARD_EDIT",
    "OPERAND_REWRITE",
    "POISON_REWRITE",
    "kernel_bitcode",
)
load(":proofs.bzl", "stand_in_canary", "stand_in_proof")

_SOURCES = [
    "fs/file",
    "fs/mnt_idmapping",
    "fs/stat",
    "init/init_task",
    "kernel/cred",
    "kernel/user",
    "arch/lkl/kernel/irq",
    "arch/lkl/kernel/threads",
    "arch/lkl/lib/string",
]

# The caller's memory is there, and an address is no number for crux-llvm.
_PATH_EDIT = (
    "include/linux/fs.h",
    "s/unlikely\\(get_user\\(c, path\\)\\)/" +
    "((c = *(const char __force *)path), 0)/",
)

def stat_kernel(name, series, tarball, patch, plant = None):
    """kernel_bitcode of statx, for the release `series`."""
    kernel_bitcode(
        name = name,
        edits = [_PATH_EDIT] + COPY_TO_USER_EDITS + ERROR_POINTER_EDITS +
                DESCRIPTOR_EDITS +
                ([GUARD_EDIT] if series == "latest" else []),
        glue = "stat_glue",
        glue_in = "fs",
        glue_includes = ["error_pointers.h"],
        patch = patch,
        plant = plant,
        rewrite = " -e '%s' -e '%s'" % (OPERAND_REWRITE, POISON_REWRITE),
        sources = _SOURCES,
        tarball = tarball,
    )

# As xattrs.bzl's.
_STRATEGY = "always-merge"

# Each run's harness defines.
_RUNS = {
    "by_path": ["BY=kPath"],
    "by_descriptor": ["BY=kDescriptor"],
}

def stat_proofs(name, kernel, vacuity):
    """`NAME_RUN_proof_test` for each run, over `kernel`.

    With `vacuity`, also the `NAME_RUN_vacuity_END_test` of each.
    """
    for run, defines in _RUNS.items():
        stand_in_proof(
            name = "%s_%s" % (name, run),
            calls = "stat_calls",
            defines = defines,
            kernel = kernel,
            reached = ["done", "refused"] if vacuity else [],
            strategy = _STRATEGY,
        )

def stat_canary(name, kernel, what, plant = None, run = "by_descriptor"):
    """stand_in_canary of the run `run`."""
    stand_in_canary(
        name = name,
        calls = "stat_calls",
        defines = _RUNS[run],
        kernel = kernel,
        plant = plant,
        strategy = _STRATEGY,
        what = what,
    )
