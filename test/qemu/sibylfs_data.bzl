# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What a guest needs to run SibylFS on a file system (guest/sibylfs.h)."""

load("//test/qemu:labels.bzl", "own")

# For qemu_cc_test's data.
SIBYLFS_DATA = [own(label) for label in [
    "//third_party/sibylfs:fs_test_check",
    "//third_party/sibylfs:fs_test_posix",
    "//third_party/sibylfs:test_suite",
    "//test/qemu:sibylfs_accounts",
]]
