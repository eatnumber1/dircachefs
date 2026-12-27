# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls wrap_manifest and style_findings_here refuse.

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

def style_constraint_refusal(name, constraint):
    """Why style_findings_here refuses a target_compatible_with that is no
    select(): it holds in every build or in none."""
    return refusal(
        "%s: target_compatible_with %s holds in no build" % (
            name,
            constraint,
        ),
        "write it as a select() over //conditions:default, " +
        "//tools/build_settings:asan_build or //tools/build_settings:ubsan_build",
        "tools/style_checks.bzl, \"_build_of: compatible\"",
    )

def style_build_refusal(name, constraint):
    """Why style_findings_here refuses a select() with no arm that holds in
    the plain (x86-64), asan or ubsan build: a target incompatible with the
    CPU the checks run on is one of them, since analysed as it is it would
    make //tools:style_checks_test incompatible, which Bazel skips."""
    return refusal(
        "%s: target_compatible_with %s holds in no build " % (
            name,
            constraint,
        ) + "style_findings knows (plain on x86-64, asan, ubsan)",
        "make an arm of the select one of those builds: " +
        "//conditions:default, //tools/build_settings:asan_build or " +
        "//tools/build_settings:ubsan_build (a sum of selects and lists holds in a " +
        "build only if every term does: write one select, the arms merged)",
        "tools/style_checks.bzl, \"_build_of: compatible\"",
    )
