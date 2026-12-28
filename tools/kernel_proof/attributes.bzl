# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls that change an object's attributes: the kernel's code of them, and
the runs of their proof.

harness_attribute_calls.cc says what is proved.
"""

load(
    ":kernel_bitcode.bzl",
    "DESCRIPTOR_EDITS",
    "ERROR_POINTER_EDITS",
    "GUARD_EDIT",
    "OPERAND_REWRITE",
    "POISON_REWRITE",
    "kernel_bitcode",
)
load(":proofs.bzl", "stand_in_canary", "stand_in_proof")

_SOURCES = [
    "fs/attr",
    "fs/file",
    "fs/inode",
    "fs/mnt_idmapping",
    "fs/open",
    "fs/utimes",
    "init/init_task",
    "kernel/capability",
    "kernel/cred",
    "kernel/groups",
    "kernel/time/time",
    "kernel/user",
    "lib/atomic64",
    "security/commoncap",
    "arch/lkl/kernel/irq",
    "arch/lkl/kernel/threads",
    "arch/lkl/lib/string",
]

# Nobody freezes the file system: its count of writers is one of each CPU, which
# has no place without the kernel's linker script.
def _freeze_edits(series):
    header = "include/linux/fs%s.h" % ("/super" if series == "latest" else "")
    return [
        (header, "s/^\\tpercpu_down_read(_freezable)?\\(sb->s_writers.*/\\t;/"),
        (header, "s/^\\tpercpu_up_read\\(sb->s_writers.*/\\t;/"),
    ]

# LKL has no swap, so that no file is one of it.
_SWAP_EDIT = (
    "include/linux/fs.h",
    "s/^#ifdef CONFIG_SWAP/#if 1/",
)

def attribute_kernel(name, series, tarball, patch, plant = None):
    """kernel_bitcode of the calls on attributes, for the release `series`."""
    kernel_bitcode(
        name = name,
        edits = [_SWAP_EDIT] + _freeze_edits(series) + ERROR_POINTER_EDITS +
                DESCRIPTOR_EDITS +
                ([GUARD_EDIT] if series == "latest" else []),
        glue = "attribute_glue",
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
    "chmod": ["CALL=kChmod"],
    "chown": ["CALL=kChown"],
    "utimens": ["CALL=kUtimens"],
    "truncate": ["CALL=kTruncate"],
    "ftruncate": ["CALL=kFtruncate"],
}

def attribute_proofs(name, kernel, vacuity):
    """`NAME_RUN_proof_test` for each run, over `kernel`.

    With `vacuity`, also the `NAME_RUN_vacuity_END_test` of each.
    """
    for run, defines in _RUNS.items():
        stand_in_proof(
            name = "%s_%s" % (name, run),
            calls = "attribute_calls",
            defines = defines,
            kernel = kernel,
            reached = ["done", "refused"] if vacuity else [],
            strategy = _STRATEGY,
        )

def attribute_canary(name, kernel, run, what, plant = None):
    """stand_in_canary of the run `run`."""
    stand_in_canary(
        name = name,
        calls = "attribute_calls",
        defines = _RUNS[run],
        kernel = kernel,
        plant = plant,
        strategy = _STRATEGY,
        what = what,
    )
