# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls wrapped_qemu_cc_test refuses.

Each *_refusal function returns the refusal message, or None for an
acceptable call; wrapper_calls.bzl passes it to fail(). The messages are made
by refusal() of test/qemu/refusals.bzl (what is wrong; fix: what the author
changes; see where the requirement is stated), and //tools:repo_shape_test
reads this file and fails a *_refusal function that returns anything else,
and a rule that names no file or section of a file.
dcfs/testonly/refusals_test.bzl pins every message.
"""

load("//test/qemu:refusals.bzl", "refusal")

def wrappers_refusal(name, wrappers):
    """Why wrapped_qemu_cc_test(name) refuses `wrappers`, or None."""
    if wrappers in ["suite", "scenario", "off"]:
        return None
    return refusal(
        "%s: wrappers is suite, scenario or off: %s" % (name, wrappers),
        "set wrappers to \"suite\", \"scenario\" or \"off\"",
        "dcfs/testonly/wrapper_calls.bzl, \"wrapped_qemu_cc_test: wrappers\"",
    )
