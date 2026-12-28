# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""fallocate and copy_file_range: the kernel's code of them, and the runs of
their proof.

harness_space_calls.cc says what is proved.
"""

load(
    ":kernel_bitcode.bzl",
    "COPY_TO_USER_EDITS",
    "DESCRIPTOR_EDITS",
    "OPERAND_REWRITE",
    "POISON_REWRITE",
    "SWAP_EDIT",
    "kernel_bitcode",
)
load(":proofs.bzl", "stand_in_canary", "stand_in_proof")

_SOURCES = [
    "fs/file",
    "fs/open",
    "fs/read_write",
    "init/init_task",
    "lib/atomic64",
    "arch/lkl/kernel/irq",
    "arch/lkl/kernel/threads",
    "arch/lkl/lib/string",
]

def space_kernel(name, tarball, patch, plant = None):
    """kernel_bitcode of fallocate and copy_file_range."""
    kernel_bitcode(
        name = name,
        edits = [SWAP_EDIT] + COPY_TO_USER_EDITS + DESCRIPTOR_EDITS,
        glue = "space_glue",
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

_MOVED = ["moved", "none", "refused"]

def _copy(where, way, shares):
    return [
        "CALL=kCopyFileRange",
        "FROM=" + where,
        "WAY=" + way,
        "ALLOCATES=true",
        "SHARES=" + shares,
    ]

def _fallocate(allocates):
    return [
        "CALL=kFallocate",
        "FROM=kSameFileSystem",
        "WAY=kReadAndWrite",
        "ALLOCATES=" + allocates,
        "SHARES=false",
    ]

# Each run's harness defines, and the ends that it has.
_RUNS = {
    "fallocate": (_fallocate("true"), ["none", "refused"]),
    "fallocate_without": (_fallocate("false"), ["refused"]),
} | {
    "copy_%s_%s" % (from_name, way_name): (
        _copy(where, way, shares),
        _MOVED if reachable or way == "kOwn" and where == "kSameType" else [
            "refused",
        ],
    )
    for from_name, where, reachable in [
        ("same_file", "kSameFile", True),
        ("same_file_system", "kSameFileSystem", True),
        ("same_type", "kSameType", False),
        ("another_type", "kAnotherType", False),
    ]
    for way_name, way, shares in [
        ("read_and_write", "kReadAndWrite", "false"),
        ("clone", "kClone", "true"),
        ("clone_refused", "kClone", "false"),
        ("own", "kOwn", "false"),
    ]
}

# The releases without FALLOC_FL_WRITE_ZEROES.
_WITHOUT_WRITE_ZEROES = ["6_12"]

def _defines(run, series):
    zeroes = "false" if series in _WITHOUT_WRITE_ZEROES else "true"
    return _RUNS[run][0] + ["WRITES_ZEROES=" + zeroes]

def space_proofs(name, series, kernel, vacuity):
    """`NAME_RUN_proof_test` for each run, over `kernel`, of release `series`.

    With `vacuity`, also the `NAME_RUN_vacuity_END_test` of each.
    """
    for run, (_, reached) in _RUNS.items():
        stand_in_proof(
            name = "%s_%s" % (name, run),
            calls = "space_calls",
            config = _CONFIG,
            defines = _defines(run, series),
            kernel = kernel,
            reached = reached if vacuity else [],
            strategy = _STRATEGY,
        )

def space_canary(name, kernel, run, what, plant = None, series = "latest"):
    """stand_in_canary of the run `run`."""
    stand_in_canary(
        name = name,
        calls = "space_calls",
        config = _CONFIG,
        defines = _defines(run, series),
        kernel = kernel,
        plant = plant,
        strategy = _STRATEGY,
        what = what,
    )
