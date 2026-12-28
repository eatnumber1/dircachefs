# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""TABLES: what this repository has measured and decided of its guest tests.

bedrock's macros (@bedrock//test/qemu:qemu_test.bzl and its others) take it as
`tables`, so a guest test here has its timeout class, its kernel variants and
its needs from the files below.
"""

load("@bedrock//test/qemu:guest_tables.bzl", "guest_tables")
load("//test/qemu:guest_limits.bzl", "GUEST_LIMITS", "UNMEASURED")
load("//test/qemu:kernel_variants.bzl", "NOT_ON", "PUSH")
load("//test/qemu:labels.bzl", "own")

TABLES = guest_tables(
    limits = GUEST_LIMITS,
    needs = own("//test/qemu:test_needs.txt"),
    not_on = NOT_ON,
    push = PUSH,
    unmeasured = UNMEASURED,
)
