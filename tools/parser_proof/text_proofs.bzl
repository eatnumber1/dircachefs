# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The proofs of functions that read a text and make no system call.

`text_proof` makes, for a harness over text_harness.h, the tests that
`call_proof` (proofs.bzl) makes for a function that makes system calls, without
the stubs of the calls: for a library of any package, `lib`, of which `src` is
the source that the planted mistakes change.
"""

load("@bedrock//bedrock/proof:bitcode.bzl", "NOT_BUILT_NATIVELY", "bitcode")
load("@bedrock//bedrock/proof:crux.bzl", "crux_module", "crux_run", "reached_lines")
load("@bedrock//bedrock/proof:verdict_test.bzl", "plant_source", "verdict_test")
load("@rules_cc//cc:defs.bzl", "cc_library")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

def _text_run(
        name,
        source,
        lib,
        defines,
        stubs,
        last,
        deps,
        flags = [],
        rewrite = [],
        strategy = "always-merge",
        plants = [],
        keep = None,
        stop_at_first = False,
        lines = False):
    cc_library(
        name = name + "_lib",
        srcs = [source],
        local_defines = defines,
        deps = [
            ":text_harness",
            lib,
            "@llvm-raw//:c++_proof",
        ] + deps,
        tags = NOT_BUILT_NATIVELY,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    builds = {"_bc": []} | ({"_lines_bc": ["-gline-tables-only"]} if lines else {})
    for suffix, more_flags in builds.items():
        bitcode(
            name = name + suffix,
            dep = ":" + name + "_lib",
            overrides = ["@bedrock//bedrock/proof:stubs"] + stubs,
            only_needed = True,
            last = last,
            flags = flags + more_flags,
            plants = plants,
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
    crux_module(
        name + "_module",
        ":" + name + "_bc",
        extract = False,
        rewrite = rewrite,
    )
    crux_run(
        name + "_crux",
        ":" + name + "_module",
        keep = keep,
        strategy = strategy,
        stop_at_first = stop_at_first,
    )
    if lines:
        reached_lines(
            name + "_lines",
            ":" + name + "_lines_bc",
            files = "dcfs/",
            rewrite = rewrite,
            strategy = strategy,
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
        flags = [],
        rewrite = [],
        strategy = "always-merge",
        lines = False,
        deps = []):
    """A function that reads a text, proved as it is (`source` says what).

    Tests: `NAME_proof_test`; `NAME_vacuity_accept_test` and `_refuse_test`,
    green only if crux finds an answer of each kind; and for each of `plants`, a
    break in `src` that crux must find: its name, what the disproved check is
    named ("memory" for a read outside the text), the text and what is put in
    its place. `last` are the libraries that replace a stub of stubs.cc, and
    `flags` more flags of the compiler's (bitcode.bzl), and `rewrite`
    crux_module's (crux.bzl). `strategy` is crux_run's: split-dfs for a harness
    whose every case is a path of its own. A run of it that is to find something
    ends at its first find, which must then be the one named. With `lines` the
    lines of dcfs that it runs count as covered (proofs.bzl, call_proof).
    """
    _text_run(
        name,
        source,
        lib,
        defines,
        stubs,
        last,
        deps,
        flags,
        rewrite,
        strategy,
        lines = lines,
    )
    proved = "merged" if strategy == "always-merge" else "valid"
    verdict_test(name + "_proof_test", name, [proved])
    stop_at_first = strategy != "always-merge"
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
            flags,
            rewrite,
            strategy,
            stop_at_first = stop_at_first,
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
            # The file that it is a copy of is checked in its own library, whose
            # deps are not known here.
            features = ["-layering_check"],
            tags = NOT_BUILT_NATIVELY,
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
            flags,
            rewrite,
            strategy,
            [":" + run + "_plant_lib"],
            # A run that prints its whole memory for each find (crux_run).
            keep = what if what == "memory" else None,
            stop_at_first = stop_at_first,
        )
        verdict_test(run + "_canary_test", run, ["found", what])
