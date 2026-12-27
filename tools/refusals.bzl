# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls wrap_manifest refuses.

Each *_refusal function returns the refusal message, or None for an
acceptable call; the .bzl files of this directory pass it to fail(). The
messages are made by refusal() of test/qemu/refusals.bzl (what is wrong;
fix: what the author changes; see where the requirement is stated), and
//tools/repo_shape:declared_files_test reads this file and fails a *_refusal
function that returns anything else, and a rule that names no file or section
of a file.
Every fail() of a .bzl file of this directory takes one of them.
tools/refusals_test.bzl pins every message.
"""

load("//test/qemu:refusals.bzl", "refusal")

def wrap_uncounted_refusal(label, labels):
    """Why wrap_manifest refuses `label` among its uncounted, or None."""
    if label not in labels:
        return refusal(
            "uncounted lists %s, which is not one of the binaries" % label,
            "remove it from UNCOUNTED_WRAP_BINARIES, or add the label " +
            "to WRAP_BINARIES (tools/BUILD.bazel)",
            "tools/wrap_binaries.bzl",
        )
    return None
