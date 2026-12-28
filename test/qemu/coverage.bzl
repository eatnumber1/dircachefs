# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Coverage plumbing of the QEMU test macros (step 7.2).

Under `bazel coverage` the test binaries and dcfs are built with clang's
source-based coverage; the guest writes their .profraw files, tars them onto
an extra virtio disk, and run-qemu.sh turns them into an lcov file in
COVERAGE_DIR (cov_collect.h). In any other build these return nothing.
"""

load("//test/qemu:labels.bzl", "own", "own_rootpath")

COVERAGE_BUILD = own("@bedrock//tools/build_settings:coverage_build")

# The binaries of the shared e2e initramfs that are our code, beside the daemon
# (guest_filesystem.bzl).
E2E_COVERAGE_OBJECTS = [
    own("//tools/base:fhtest"),
    own("//tools/base:testutil"),
]

_TOOLS = [
    own("//test/qemu:cov_collect"),
    own("@dcfs_llvm//:bin/llvm-cov"),
    own("@dcfs_llvm//:llvm-cov"),
    own("@dcfs_llvm//:bin/llvm-profdata"),
    own("@dcfs_llvm//:llvm-profdata"),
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
