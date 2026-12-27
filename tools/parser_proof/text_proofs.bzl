# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The proofs of functions that read a text and make no system call.

`text_proof` makes, for a harness over text_harness.h, the tests that
`call_proof` (proofs.bzl) makes for a function that makes system calls, without
the stubs of the calls: for a library of any package, `lib`, of which `src` is
the source that the planted mistakes change.
"""

load("@rules_cc//cc:defs.bzl", "cc_library")
load("//bedrock/proof:bitcode.bzl", "bitcode")
load("//bedrock/proof:crux.bzl", "crux_module", "crux_run")
load("//bedrock/proof:verdict_test.bzl", "plant_source", "verdict_test")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

def _text_run(
        name,
        source,
        lib,
        defines,
        stubs,
        last,
        deps,
        plants = [],
        keep = None):
    cc_library(
        name = name + "_lib",
        srcs = [source],
        local_defines = defines,
        deps = [
            ":text_harness",
            lib,
            "@llvm-raw//:c++_proof",
        ] + deps,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    bitcode(
        name = name + "_bc",
        dep = ":" + name + "_lib",
        overrides = ["//bedrock/proof:stubs"] + stubs,
        only_needed = True,
        last = last,
        plants = plants,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    crux_module(name + "_module", ":" + name + "_bc", extract = False)
    crux_run(
        name + "_crux",
        ":" + name + "_module",
        keep = keep,
        strategy = "always-merge",
    )

def text_proof(
        name,
        source,
        lib,
        src,
        plants = [],
        plant_deps = [],
        defines = [],
        stubs = [],
        last = [],
        deps = []):
    """A function that reads a text, proved as it is (`source` says what).

    Tests: `NAME_proof_test`; `NAME_vacuity_accept_test` and `_refuse_test`,
    green only if crux finds an answer of each kind; and for each of `plants`, a
    break in `src` that crux must find: its name, what the disproved check is
    named ("memory" for a read outside the text), the text and what is put in
    its place. `last` are the libraries that replace a stub of stubs.cc.
    """
    _text_run(name, source, lib, defines, stubs, last, deps)
    verdict_test(name + "_proof_test", name, ["merged"])
    for side in ["accept", "refuse"]:
        run = "%s_vacuity_%s" % (name, side)
        _text_run(
            run,
            source,
            lib,
            defines + ["VACUITY_" + side.upper()],
            stubs,
            last,
            deps,
        )
        verdict_test(run + "_test", run, ["found", "vacuity-" + side])
    for plant, what, old, new in plants:
        run = "%s_plant_%s" % (name, plant)
        plant_source(
            name = run + "_plant",
            src = src,
            substitutions = {old: new},
        )
        cc_library(
            name = run + "_plant_lib",
            srcs = [":" + run + "_plant"],
            deps = [lib] + plant_deps,
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
        _text_run(
            run,
            source,
            lib,
            defines,
            stubs,
            last,
            deps,
            [":" + run + "_plant_lib"],
            # A run that prints its whole memory for each find (crux_run).
            keep = what if what == "memory" else None,
        )
        verdict_test(run + "_canary_test", run, ["found", what])
