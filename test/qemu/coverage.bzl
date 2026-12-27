# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Coverage plumbing of the QEMU test macros (step 7.2).

Under `bazel coverage` the test binaries and dcfs are built with clang's
source-based coverage; the guest writes their .profraw files, tars them onto
an extra virtio disk, and run-qemu.sh turns them into an lcov file in
COVERAGE_DIR (scripts/cov-lcov.sh). In any other build these return nothing.
"""

load("//test/qemu:labels.bzl", "own", "own_rootpath")

COVERAGE_BUILD = own("@bedrock//tools/build_settings:coverage_build")

# The binaries of the shared e2e initramfs that are our code, beside the daemon
# (guest_filesystem.bzl).
_E2E_OBJECTS = [
    own("//tools/base:fhtest"),
    own("//tools/base:testutil"),
]

# The rare helpers (guest_helpers.bzl) that coverage measures, by name.
_RARE_HELPER_OBJECTS = {
    "dcfs_bench": own("//bench:dcfs_bench"),
}

def e2e_coverage_objects(helpers):
    """The measured binaries, beside the daemon, of a script guest.

    Args:
        helpers: the guest's rare helpers (guest_helpers.bzl). A guest holds no
            other, so it can cover no line of one that is left out here.

    Returns:
        Their labels.
    """
    return _E2E_OBJECTS + [
        _RARE_HELPER_OBJECTS[helper]
        for helper in helpers
        if helper in _RARE_HELPER_OBJECTS
    ]

_TOOLS = [
    own("//test/qemu:cov_collect"),
    own("//test/qemu:scripts/cov-lcov.sh"),
    own("@dcfs_llvm//:bin/llvm-cov"),
    own("@dcfs_llvm//:bin/llvm-profdata"),
    own("@dcfs_llvm//:runtime_libs"),
]

def coverage_data(objects):
    """Runfiles for run-qemu.sh's coverage step: the LLVM tools and the instrumented binaries."""
    return select({
        COVERAGE_BUILD: _TOOLS + objects,
        "//conditions:default": [],
    })

def coverage_args(objects):
    """run-qemu.sh flags naming the tools and the instrumented binaries."""
    return select({
        COVERAGE_BUILD: [
            "--cov-collect",
            own_rootpath("//test/qemu:cov_collect"),
            "--cov-script",
            own_rootpath("//test/qemu:scripts/cov-lcov.sh"),
            "--cov-llvm-profdata",
            own_rootpath("@dcfs_llvm//:bin/llvm-profdata"),
            "--cov-llvm-cov",
            own_rootpath("@dcfs_llvm//:bin/llvm-cov"),
        ] + [
            a
            for o in objects
            for a in ["--cov-object", "$(rootpath %s)" % o]
        ],
        "//conditions:default": [],
    })
