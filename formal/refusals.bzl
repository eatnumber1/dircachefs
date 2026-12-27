# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls tla_trace_test and the access-time matrix refuse.

Each *_refusal function returns the refusal message, or None for an
acceptable call; the macro or rule passes it to fail(). The messages are made
by refusal() of test/qemu/refusals.bzl (what is wrong; fix: what the author
changes; see where the requirement is stated), and
//tools/repo_shape:declared_files_test reads this file and fails a *_refusal
function that returns anything else, and a rule that names no file or section
of a file.
formal/refusals_test.bzl pins every message.
"""

load("//test/qemu:refusals.bzl", "refusal")

def tla_trace_guest_script_refusal(name, unit, guest_script):
    """Why tla_trace_test(name) refuses this guest_script, or None."""
    if not unit and not guest_script:
        return refusal(
            "tla_trace_test(%s): guest_script is required unless unit = True" %
            name,
            "set guest_script to the guest/*.sh script to run, or set " +
            "unit = True",
            "formal/trace.bzl, \"tla_trace_test: guest_script\"",
        )
    return None

def tla_trace_uml_refusal(name, uml, unit):
    """Why tla_trace_test(name) refuses uml with unit, or None."""
    if uml and unit:
        return refusal(
            "tla_trace_test(%s): uml = True with unit = True" % name,
            "drop uml, or run a guest script: the UML guest boots the " +
            "traced initramfs (//test/qemu:initramfs_traced) and not a " +
            "qemu_cc_test's",
            "formal/trace.bzl, \"tla_trace_test: uml\"",
        )
    return None

def tla_trace_timeout_refusal(name, has_timeout):
    """Why tla_trace_test(name) refuses a timeout (has_timeout), or None."""
    if has_timeout:
        return refusal(
            "tla_trace_test(%s): timeout is not a test's to set" % name,
            "delete the timeout attribute: its class is the entry of the " +
            "test's label in GUEST_LIMITS, test/qemu/guest_limits.bzl",
            "test/qemu/README.md, \"Guest timeout\"",
        )
    return None

def tla_trace_cut_list_refusal(name, has_cut_list, suite, has_allow_cuts):
    """Why tla_trace_test(name) refuses its cut list attributes, or None."""
    if has_cut_list != bool(suite):
        return refusal(
            "tla_trace_test(%s): cut_list and cut_list_suite go together" %
            name,
            "set both (the list and the suite whose lines in it are the " +
            "run's cuts) or neither",
            "formal/trace.bzl, \"tla_trace_test: cut_list\"",
        )
    if has_cut_list and has_allow_cuts:
        return refusal(
            "tla_trace_test(%s): allow_cuts beside a cut list" % name,
            "delete allow_cuts: a cut list allows the categories it lists",
            "formal/trace.bzl, \"tla_trace_test: cut_list\"",
        )
    return None

def atime_property_refusal(name, prop, properties):
    """Why atime_run(name) refuses a recorded violated property, or None."""
    if prop not in properties:
        return refusal(
            "%s: the recorded result lists %s as violated, which is no " %
            (name, prop) + "property of atime_matrix.tla",
            "regenerate formal/atime_results.bzl from the model as the " +
            "header of formal/atime_matrix.bzl says, so every property " +
            "named is one of PROPERTIES",
            "formal/atime_matrix.bzl, \"atime_run: result\"",
        )
    return None

def atime_result_refusal(name, results):
    """Why atime_matrix refuses the pair `name` with no recorded result."""
    if name not in results:
        return refusal(
            "%s: no recorded result in formal/atime_results.bzl" % name,
            "run the pair as a survey and regenerate " +
            "formal/atime_results.bzl as the header of " +
            "formal/atime_matrix.bzl says",
            "formal/atime_matrix.bzl, \"atime_matrix: results\"",
        )
    return None
