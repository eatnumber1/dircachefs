# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A file system as a module that depends on the repository describes it.

Its daemon is the repository's example, which the tests here start under a name
of their own.
"""

load("@dircachefs//test/qemu:guest_filesystem.bzl", "guest_filesystem")

FILE_SYSTEM = guest_filesystem(
    name = "own_loopback",
    daemons = {"plain": "@dircachefs//examples/loopback"},
    limits = {
        "//file_system:guest_test": ("short", 5, 5, 6, "2026-12-26", "plain"),
        "//file_system:guest_test_6_12": ("short", 5, 5, 6, "2026-12-26", "plain"),
        "//file_system:guest_test_latest": ("short", 5, 5, 6, "2026-12-26", "plain"),
        "//file_system:pynfs_0_test_uml": ("moderate", 5, 20, 28, "2026-12-26", "plain"),
        "//file_system:pynfs_1_test_uml": ("moderate", 5, 20, 28, "2026-12-26", "plain"),
        "//file_system:pynfs_2_test_uml": ("moderate", 5, 20, 28, "2026-12-26", "plain"),
        "//file_system:pynfs_3_test_uml": ("moderate", 5, 20, 28, "2026-12-26", "plain"),
    },
)
