# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The builds in which the shipped binary is not what a target looks at."""

# An instrumented main is not the shipped binary, and the profile runtime may
# bring banned names of its own: the tests of the shipped binary
# (//tools:shipped_glibc_test, banned_symbols_test) and the release bundle,
# which holds it, skip these builds.
BANNED_SYMBOLS_COMPATIBLE = select({
    "//test/qemu:asan_build": ["@platforms//:incompatible"],
    "//test/qemu:ubsan_build": ["@platforms//:incompatible"],
    "//test/qemu:msan_build": ["@platforms//:incompatible"],
    "//test/qemu:coverage_build": ["@platforms//:incompatible"],
    "//conditions:default": [],
})
