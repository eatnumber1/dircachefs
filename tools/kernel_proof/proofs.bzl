# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The stand-ins of the kernel's calls, proved against the kernel's own code.

The bitcode of the kernel (kernel_bitcode.bzl) is GPL code, so what is linked
with it here is under the GPL too, and nothing else of the repository is:
the harnesses say what is proved.
"""

load("@bedrock//bedrock/proof:bitcode.bzl", "NOT_BUILT_NATIVELY", "bitcode")
load("@bedrock//bedrock/proof:crux.bzl", "crux_module", "crux_run")
load("@bedrock//bedrock/proof:verdict_test.bzl", "plant_source", "verdict_test")
load("@rules_cc//cc:defs.bzl", "cc_library")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

# What each harness asks of the kernel's code.
_GLUE_HEADERS = {
    "attribute_calls": ":attribute_glue_header",
    "credential_calls": ":kernel_glue_header",
    "io_calls": ":io_glue_header",
    "name_calls": ":name_glue_header",
    "open_calls": ":open_glue_header",
    "space_calls": ":space_glue_header",
    "stat_calls": ":stat_glue_header",
    "sync_calls": ":sync_glue_header",
    "xattr_calls": ":xattr_glue_header",
}

# crux does not read the vectors that clang makes of these.
_COPTS = {
    "attribute_calls": ["-fno-slp-vectorize"],
    "io_calls": ["-fno-slp-vectorize"],
    "open_calls": ["-fno-slp-vectorize"],
    "space_calls": ["-fno-slp-vectorize"],
    "stat_calls": ["-fno-slp-vectorize"],
    "sync_calls": ["-fno-slp-vectorize"],
    "xattr_calls": ["-fno-slp-vectorize"],
}

# crux_run's own: it keeps paths apart.
_STRATEGY = "split-dfs"

def _run(
        name,
        kernel,
        calls,
        stand_ins = None,
        defines = [],
        keep = None,
        strategy = _STRATEGY,
        config = None):
    cc_library(
        name = name + "_lib",
        srcs = ["harness_%s.cc" % calls],
        copts = _COPTS.get(calls, []),
        local_defines = defines,
        deps = [
            ":%s_header" % calls,
            _GLUE_HEADERS[calls],
            stand_ins or ":" + calls,
        ],
        tags = NOT_BUILT_NATIVELY,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    bitcode(
        name = name + "_bc",
        dep = ":" + name + "_lib",
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    crux_module(
        name + "_module",
        ":" + name + "_bc",
        extract = False,
        library = kernel,
        ready = True,
    )
    crux_run(
        name + "_crux",
        ":" + name + "_module",
        config = config,
        keep = keep,
        strategy = strategy,
    )

def stand_in_proof(
        name,
        kernel,
        reached,
        calls = "credential_calls",
        defines = [],
        vacuity_defines = [],
        strategy = _STRATEGY,
        config = None):
    """`NAME_proof_test`, and a `NAME_vacuity_X_test` for each of `reached`.

    The latter are green only if crux finds an input that comes to that end of
    a call (VACUITY in the harness).

    Args:
      name: of the proof.
      kernel: the kernel's module.
      reached: the ends of the calls.
      calls: the stand-ins, CALLS.cc, whose harness is harness_CALLS.cc.
      defines: the harness's.
      vacuity_defines: the harness's besides, where only the ends are looked
        for: fewer inputs, that come to each.
      strategy: crux_run's.
      config: crux_run's.
    """
    _run(
        name,
        kernel,
        calls,
        config = config,
        defines = defines,
        strategy = strategy,
    )
    proved = "merged" if strategy == "always-merge" else "valid"
    verdict_test(name + "_proof_test", name, [proved])
    if not reached:
        return
    vacuous = name + "_vacuity"
    _run(
        vacuous,
        kernel,
        calls,
        config = config,
        defines = defines + vacuity_defines + ["VACUITY"],
        strategy = strategy,
    )
    for end in reached:
        verdict_test(
            "%s_%s_test" % (vacuous, end),
            vacuous,
            ["found", "vacuity-" + end],
        )

def stand_in_canary(
        name,
        kernel,
        what,
        plant = None,
        calls = "credential_calls",
        defines = [],
        strategy = _STRATEGY,
        config = None):
    """`NAME_canary_test`: green only if crux disproves the check `what`.

    `plant` is the text of CALLS.cc to replace and what to put there, or none,
    for a `kernel` with the break. `calls`, `defines`,
    `strategy` and `config` are stand_in_proof's.
    """
    stand_ins = None
    if plant:
        old, new = plant
        plant_source(
            name = name + "_plant",
            src = calls + ".cc",
            substitutions = {old: new},
        )
        stand_ins = ":" + name + "_plant_lib"
        cc_library(
            name = name + "_plant_lib",
            srcs = [":" + name + "_plant"],
            copts = _COPTS.get(calls, []),
            deps = [":%s_header" % calls],
            tags = NOT_BUILT_NATIVELY,
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
    _run(
        name,
        kernel,
        calls,
        stand_ins,
        defines,
        config = config,
        keep = what,
        strategy = strategy,
    )
    verdict_test(name + "_canary_test", name, ["found", what])
