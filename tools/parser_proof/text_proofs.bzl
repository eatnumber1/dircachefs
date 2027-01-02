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

def _part(part, parts):
    """The defines of run `part` of `parts` (part.h)."""
    return ["PART=%d" % part, "PARTS=%d" % parts] if parts > 1 else []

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
        parts = 1,
        shown_in = {},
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

    `parts` and `shown_in` are call_proof's: the cases of `source` in that many
    runs (NAME_part_1_proof_test and so on, each with vacuity runs of its own),
    and the run that shows a plant, if it is not run 0.
    """
    for shown, part in shown_in.items():
        if shown not in [plant[0] for plant in plants] or part >= parts:
            fail("%s: no run %d, or no plant %s" % (name, part, shown))
    proved = "merged" if strategy == "always-merge" else "valid"
    runs = [
        (name if part == 0 else "%s_part_%d" % (name, part), _part(part, parts))
        for part in range(parts)
    ]
    for run, of_part in runs:
        _text_run(
            run,
            source,
            lib,
            defines + of_part,
            stubs,
            last,
            deps,
            flags,
            rewrite,
            strategy,
            lines = lines,
        )
        verdict_test(run + "_proof_test", run, [proved])
    stop_at_first = strategy != "always-merge"
    for of_run, of_part, side in [
        (run, of_part, side)
        for run, of_part in runs
        for side in ["accept", "refuse"]
    ]:
        run = "%s_vacuity_%s" % (of_run, side)
        _text_run(
            run,
            source,
            lib,
            defines + ["VACUITY_" + side.upper()] + of_part,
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
            defines + _part(shown_in.get(plant, 0), parts),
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
