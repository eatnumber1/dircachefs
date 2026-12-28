# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""openat of what is there: the kernel's code of it, and the runs of its proof.

harness_open_calls.cc says what is proved.
"""

load(
    ":kernel_bitcode.bzl",
    "ACCESS_MODE_EDIT",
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
    "fs/file_table",
    "fs/fs_struct",
    "fs/inode",
    "fs/mnt_idmapping",
    "fs/namei",
    "fs/open",
    "init/init_task",
    "kernel/capability",
    "kernel/cred",
    "kernel/groups",
    "kernel/user",
    "lib/atomic64",
    "lib/errseq",
    "lib/find_bit",
    "lib/lockref",
    "security/commoncap",
    "arch/lkl/kernel/irq",
    "arch/lkl/kernel/threads",
    "arch/lkl/lib/string",
]

_EDITS = [
    ACCESS_MODE_EDIT,
    # A name's hash is salted with the address of its directory, which crux-llvm
    # cannot use as a number.
    (
        "fs/namei.c",
        "s/init_name_hash\\([^)]+\\)/init_name_hash(NULL)/",
    ),
    # The file that is installed is known here only as "no errno", and crux-llvm
    # looks for it in all of memory. The glue says which it is.
    (
        "fs/file.c",
        "s/^\\tif \\(WARN_ON_ONCE\\(unlikely\\(file->f_mode & " +
        "FMODE_BACKING\\)\\)\\)/" +
        "\\tfile = kernel_proof_known_file(file);\\n&/",
    ),
    (
        "fs/file.c",
        "s/^void fd_install\\(/struct file *kernel_proof_known_file(" +
        "struct file *file);\\n&/",
    ),
]

def open_kernel(name, series, tarball, patch, plant = None):
    """kernel_bitcode of openat, for the release `series`."""
    kernel_bitcode(
        name = name,
        edits = _EDITS + ERROR_POINTER_EDITS + DESCRIPTOR_EDITS +
                ([GUARD_EDIT] if series == "latest" else []),
        glue = "open_glue",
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

_CONFIG = "hash_consing.conf"

# Each run's harness defines.
_RUNS = {
    "any": ["NO_DESCRIPTOR=false"],
    "without_descriptor": ["NO_DESCRIPTOR=true"],
}

def open_proofs(name, kernel, vacuity):
    """`NAME_RUN_proof_test` for each run, over `kernel`.

    With `vacuity`, also the `NAME_any_vacuity_END_test`s.
    """
    for run, defines in _RUNS.items():
        stand_in_proof(
            name = "%s_%s" % (name, run),
            calls = "open_calls",
            config = _CONFIG,
            defines = defines,
            kernel = kernel,
            reached = ["opened", "refused"] if vacuity and run == "any" else [],
            strategy = _STRATEGY,
        )

def open_canary(name, kernel, what, plant = None, run = "any"):
    """stand_in_canary of the run `run`."""
    stand_in_canary(
        name = name,
        calls = "open_calls",
        config = _CONFIG,
        defines = _RUNS[run],
        kernel = kernel,
        plant = plant,
        strategy = _STRATEGY,
        what = what,
    )
