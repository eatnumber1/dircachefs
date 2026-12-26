# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The loopback file system, as the guest tests take it (`fs = LOOPBACK`)."""

load("//test/qemu:guest_filesystem.bzl", "guest_filesystem")

LOOPBACK = guest_filesystem(
    name = "loopback",
    daemons = {"plain": "//examples/loopback"},
)
