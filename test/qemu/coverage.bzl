# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Coverage plumbing of the QEMU test macros (step 7.2).

Under `bazel coverage` the test binaries and dcfs are built with clang's
source-based coverage; the guest writes their .profraw files, tars them onto
an extra virtio disk, and run-qemu.sh turns them into an lcov file in
COVERAGE_DIR (scripts/cov-lcov.sh). In any other build these return nothing.
"""

COVERAGE_BUILD = "//tools/build_settings:coverage_build"

# The binaries of the shared e2e initramfs that are our code, beside the daemon
# (guest_filesystem.bzl).
E2E_COVERAGE_OBJECTS = [
    "//tools/base:fhtest",
    "//tools/base:testutil",
    "//bench:dcfs_bench",
]

_TOOLS = [
    "//test/qemu:cov_collect",
    "//test/qemu:scripts/cov-lcov.sh",
    "@dcfs_llvm//:bin/llvm-cov",
    "@dcfs_llvm//:bin/llvm-profdata",
    "@dcfs_llvm//:runtime_libs",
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
            "$(rootpath //test/qemu:cov_collect)",
            "--cov-script",
            "$(rootpath //test/qemu:scripts/cov-lcov.sh)",
            "--cov-llvm-profdata",
            "$(rootpath @dcfs_llvm//:bin/llvm-profdata)",
            "--cov-llvm-cov",
            "$(rootpath @dcfs_llvm//:bin/llvm-cov)",
        ] + [
            a
            for o in objects
            for a in ["--cov-object", "$(rootpath %s)" % o]
        ],
        "//conditions:default": [],
    })
