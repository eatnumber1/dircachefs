# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pins every refusal of qemu_kernel.

One skylib unit test per refusal, each asserting the exact message
(third_party/linux/refusals.bzl); qemu_kernel.bzl passes it to fail().
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(":refusals.bzl", "kernel_release_refusal")

def _release_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, kernel_release_refusal("k", "6.18.2"))
    for release in ["6.18", "6.18.2.1", "6.18.x", "6.19-rc1", "6.18.", ""]:
        asserts.equals(
            env,
            "release %r of k is not a stable MAJOR.MINOR.PATCH release; " %
            release + "fix: set release to what `uname -r` prints for the " +
            "pinned stable release, three numbers joined by dots; see " +
            "third_party/linux/qemu_kernel.bzl, \"qemu_kernel: release\"",
            kernel_release_refusal("k", release),
        )
    return unittest.end(env)

_release_test = unittest.make(_release_impl)

def linux_refusals_test_suite(name):
    """Declares the small test of the refusal and a test_suite `name`."""
    test_name = name + "_release"
    _release_test(name = test_name, size = "small", timeout = "short")
    native.test_suite(name = name, tests = [test_name])
