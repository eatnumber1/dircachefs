# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The proofs of dcfs/nfs4_acl.cc.

`acl_proof` proves a property of the file as it is, by crux-llvm on a harness
linked with it: the harness's cases are shared out among several runs. Tests:
`NAME_PART_proof_test` for each; `NAME_vacuity_accept_test` and `_refuse_test`,
green only if crux finds a case with the one answer and with the other;
`NAME_replaced_names_test`, that the stubs replace of dcfs's code and what it
uses only what acl_replaced_names.txt says; and `NAME_plant_X_canary_test` for
each planted mistake, green only if crux finds it.

The file is compiled without assert(), as Abseil's B-tree has some that take a
pointer for a number, which crux cannot.
"""

load("@bedrock//bedrock/proof:bitcode.bzl", "NOT_BUILT_NATIVELY", "bitcode", "replaced_names")
load("@bedrock//bedrock/proof:crux.bzl", "crux_module", "crux_run")
load("@bedrock//bedrock/proof:verdict_test.bzl", "plant_source", "verdict_test")
load("@rules_cc//cc:defs.bzl", "cc_library")
load("//test/qemu:cc_test.bzl", "cc_test")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

_INCLUDE = "#include \"dcfs/nfs4_acl.h\"\n"
_NO_ASSERTS = {
    _INCLUDE: "#undef NDEBUG\n#define NDEBUG\n" + _INCLUDE,
}

def _code(name, plant):
    plant_source(
        name = name + "_source",
        src = "//dcfs:nfs4_acl.cc",
        substitutions = _NO_ASSERTS | plant,
    )
    cc_library(
        name = name,
        srcs = [":" + name + "_source"],
        hdrs = ["//dcfs:nfs4_acl.h"],
        deps = [
            "@bedrock//bedrock:span_of",
            "@bedrock//bedrock:status",
            "@absl//absl/algorithm:container",
            "@absl//absl/container:btree",
            "@absl//absl/status:status_macros",
            "@absl//absl/status:statusor",
            "@absl//absl/strings",
        ],
        tags = NOT_BUILT_NATIVELY,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )

def _run(name, source, code, defines, stubs, deps, keep = None):
    cc_library(
        name = name + "_lib",
        srcs = [source],
        local_defines = defines,
        deps = [
            code,
            ":acl_common",
            "@bedrock//bedrock/proof:crucible",
            "@absl//absl/status:statusor",
            "@llvm-raw//:c++_proof",
        ] + deps,
        tags = NOT_BUILT_NATIVELY,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    bitcode(
        name = name + "_bc",
        dep = ":" + name + "_lib",
        overrides = [":acl_stubs"] + stubs,
        only_needed = True,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    crux_module(name + "_module", ":" + name + "_bc", extract = False)
    crux_run(
        name + "_crux",
        ":" + name + "_module",
        keep = keep,
        strategy = "always-merge",
    )

def acl_proof(
        name,
        source,
        parts,
        one,
        defines = [],
        stubs = [],
        replaced = [],
        deps = [],
        plants = []):
    """Proves what `source` says, in `parts` runs.

    `one` are the defines that make the harness try one case, or few, for the
    vacuity runs. `stubs` are linked over the code beside acl_stubs, and
    `replaced` are the symbols that they replace. Each of `plants` has a name,
    what the disproved check is named ("memory" for a read outside the bytes),
    the defines of the case that shows it, the text of nfs4_acl.cc and what is
    put in its place.
    """
    _code(name + "_code", {})
    for part in range(parts):
        run = "%s_%d" % (name, part)
        _run(
            run,
            source,
            ":" + name + "_code",
            defines + ["PARTS=%d" % parts, "PART=%d" % part],
            stubs,
            deps,
        )
        verdict_test(run + "_proof_test", run, ["merged"])
    whole = ["PARTS=1", "PART=0"]
    for side in ["accept", "refuse"]:
        run = "%s_vacuity_%s" % (name, side)
        _run(
            run,
            source,
            ":" + name + "_code",
            defines + whole + one + ["VACUITY_" + side.upper()],
            stubs,
            deps,
        )
        verdict_test(run + "_test", run, ["found", "vacuity-" + side])
    replaced_names(name + "_replaced", ":" + name + "_0_bc")
    cc_test(
        name = name + "_replaced_names_test",
        size = "small",
        timeout = "short",
        data = [":" + name + "_replaced.txt", "acl_replaced_names.txt"],
        env = {
            "BESIDE": " ".join(replaced),
            "MAYBE": "",
            "REPLACED": "$(rootpath :%s_replaced.txt)" % name,
            "WRITTEN": "$(rootpath acl_replaced_names.txt)",
        },
        deps = [":replaced_names_test_lib"],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    for plant, what, case, old, new in plants:
        run = "%s_plant_%s" % (name, plant)
        _code(run + "_code", {old: new})
        _run(
            run,
            source,
            ":" + run + "_code",
            defines + whole + case,
            stubs,
            deps,
            # A run that prints its whole memory for each find (crux_run).
            keep = what if what == "memory" else None,
        )
        verdict_test(run + "_canary_test", run, ["found", what])
