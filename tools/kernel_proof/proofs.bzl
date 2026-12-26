# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The stand-ins of the kernel's calls, proved against the kernel's own code.

The bitcode of the kernel (kernel_bitcode.bzl) is GPL code, so what is linked
with it here is under the GPL too, and nothing else of the repository is:
harness_credential_calls.cc says what is proved.
"""

load("@rules_cc//cc:defs.bzl", "cc_library")
load("//bedrock/proof:bitcode.bzl", "bitcode")
load("//bedrock/proof:crux.bzl", "TARGETS", "crux_run")
load("//bedrock/proof:verdict_test.bzl", "plant_source", "verdict_test")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

def _run(
        name,
        kernel,
        stand_ins = ":credential_calls",
        defines = [],
        keep = None):
    cc_library(
        name = name + "_lib",
        srcs = ["harness_credential_calls.cc"],
        local_defines = defines,
        deps = [
            ":credential_calls_header",
            ":kernel_glue_header",
            stand_ins,
        ],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    bitcode(
        name = name + "_bc",
        dep = ":" + name + "_lib",
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    native.genrule(
        name = name + "_module",
        srcs = [
            ":" + name + "_bc",
            kernel,
            "@dcfs_llvm//:lib",
        ],
        outs = [name + "_module.bc"],
        cmd = ("$(location @dcfs_llvm//:bin/llvm-link) --only-needed -o $@ " +
               "$(location :" + name + "_bc) $(location " + kernel + ")"),
        target_compatible_with = TARGETS,
        tools = ["@dcfs_llvm//:bin/llvm-link"],
    )
    crux_run(name + "_crux", ":" + name + "_module", keep = keep)

def stand_in_proof(name, kernel, reached):
    """`NAME_proof_test`, and a `NAME_vacuity_X_test` for each of `reached`.

    The latter are green only if crux finds an input that comes to that end of
    a call (VACUITY in the harness).
    """
    _run(name, kernel)
    verdict_test(name + "_proof_test", name, ["valid"])
    vacuous = name + "_vacuity"
    _run(vacuous, kernel, defines = ["VACUITY"])
    for end in reached:
        verdict_test(
            "%s_%s_test" % (vacuous, end),
            vacuous,
            ["found", "vacuity-" + end],
        )

def stand_in_canary(name, kernel, what, plant = None):
    """`NAME_canary_test`: green only if crux disproves the check `what`.

    `plant` is the text of credential_calls.cc to replace and what to put there,
    or none, for a `kernel` with the break.
    """
    stand_ins = ":credential_calls"
    if plant:
        old, new = plant
        plant_source(
            name = name + "_plant",
            src = "credential_calls.cc",
            substitutions = {old: new},
        )
        stand_ins = ":" + name + "_plant_lib"
        cc_library(
            name = name + "_plant_lib",
            srcs = [":" + name + "_plant"],
            deps = [":credential_calls_header"],
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
    _run(name, kernel, stand_ins, keep = what)
    verdict_test(name + "_canary_test", name, ["found", what])
