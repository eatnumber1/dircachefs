# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls qemu_kernel refuses.

Each *_refusal function returns the refusal message, or None for an
acceptable call; qemu_kernel.bzl passes it to fail(). The messages are made
by refusal() of test/qemu/refusals.bzl (what is wrong; fix: what the author
changes; see where the requirement is stated), and
//tools/repo_shape:declared_files_test reads this file and fails a *_refusal
function that returns anything else, and a rule that names no file or section
of a file.
third_party/linux/refusals_test.bzl pins every message.
"""

load("//test/qemu:refusals.bzl", "refusal")

def kernel_release_refusal(name, release):
    """Why qemu_kernel(name) refuses `release`, or None."""
    parts = release.split(".")
    if len(parts) != 3 or not all([part.isdigit() for part in parts]):
        return refusal(
            "release %r of %s is not a stable MAJOR.MINOR.PATCH release" %
            (release, name),
            "set release to what `uname -r` prints for the pinned stable " +
            "release, three numbers joined by dots",
            "third_party/linux/qemu_kernel.bzl, \"qemu_kernel: release\"",
        )
    return None
