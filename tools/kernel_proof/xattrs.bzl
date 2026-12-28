# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls on extended attributes: the kernel's code of them, and the runs of
their proof.

harness_xattr_calls.cc says what is proved.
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
    "fs/file",
    "fs/mnt_idmapping",
    "fs/xattr",
    "init/init_task",
    "kernel/user",
    "lib/string",
    "security/commoncap",
    "arch/lkl/kernel/irq",
    "arch/lkl/kernel/threads",
    "arch/lkl/lib/string",
]

# The caller's memory is the glue's: a copy to it is inlined here from 7.0 on.
_EDITS = [
    (
        "include/linux/uaccess.h",
        "s/return _(inline_)?copy_to_user\\(to, from, n\\);/" +
        "return kernel_proof_copy_to_user(to, from, n);/",
    ),
    (
        "include/linux/uaccess.h",
        "s/^#include <linux\\/instrumented.h>/&\\n" +
        "unsigned long kernel_proof_copy_to_user(void __user *to, " +
        "const void *from, unsigned long length);/",
    ),
]

def xattr_kernel(name, series, tarball, patch, plant = None):
    """kernel_bitcode of the calls on xattrs, for the release `series`."""
    kernel_bitcode(
        name = name,
        edits = _EDITS + ERROR_POINTER_EDITS + DESCRIPTOR_EDITS +
                ([GUARD_EDIT] if series == "latest" else []),
        glue = "xattr_glue",
        glue_in = "fs",
        glue_includes = ["error_pointers.h"],
        patch = patch,
        plant = plant,
        rewrite = " -e '%s' -e '%s'" % (OPERAND_REWRITE, POISON_REWRITE),
        sources = _SOURCES,
        tarball = tarball,
    )

# As syncs.bzl's: apart, the paths of a listxattr take minutes, and joined,
# seconds.
_STRATEGY = "always-merge"

# Each run's harness defines, and the ends that it has.
_RUNS = {
    "get": (["CALL=kGet"], ["told", "done", "refused"]),
    "set": (["CALL=kSet"], ["done", "refused"]),
    "remove": (["CALL=kRemove"], ["done", "refused"]),
    "list": (["CALL=kList"], ["told", "done", "refused"]),
}

def xattr_proofs(name, kernel, vacuity):
    """`NAME_RUN_proof_test` for each run, over `kernel`.

    With `vacuity`, also the `NAME_RUN_vacuity_END_test` of each.
    """
    for run, (defines, reached) in _RUNS.items():
        stand_in_proof(
            name = "%s_%s" % (name, run),
            calls = "xattr_calls",
            defines = defines,
            kernel = kernel,
            reached = reached if vacuity else [],
            strategy = _STRATEGY,
        )

def xattr_canary(name, kernel, run, what, plant = None):
    """stand_in_canary of the run `run`."""
    stand_in_canary(
        name = name,
        calls = "xattr_calls",
        defines = _RUNS[run][0],
        kernel = kernel,
        plant = plant,
        strategy = _STRATEGY,
        what = what,
    )
