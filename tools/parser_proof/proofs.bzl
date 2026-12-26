# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The proofs of the decoders: a target set per request shape, and canaries.

`proof_shape` makes, for one harness and its defines: a library of the harness
(testonly), its bitcode (bitcode.bzl), the module crux-llvm reads, crux-llvm's
output, and a test (verdict_test.cc) that is green only if that output says
"Valid" with every goal proved. `canary` does the same with a copy of
fusewire/fuse_wire.cc that has one planted break, and a test that is green only
if the tool finds it: a tool that stops finding things turns the canary red.

`call_proof` does all of that for a function of dcfs that makes system calls:
its harness over the stubs of the calls (io_stubs.cc), with the paths merged.
"""

load("@rules_cc//cc:defs.bzl", "cc_library", "cc_test")
load(":bitcode.bzl", "bitcode", "replaced_names")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")
load(":crux.bzl", "crux_module", "crux_run", "heap_name")

def _plant_impl(ctx):
    out = ctx.actions.declare_file(ctx.label.name + ".cc")
    ctx.actions.expand_template(
        template = ctx.file.src,
        output = out,
        substitutions = ctx.attr.substitutions,
    )
    return [DefaultInfo(files = depset([out]))]

# `src` with each key of `substitutions` replaced by its value. A key that is
# not in `src` plants nothing, and the canary of it is red.
plant_source = rule(
    implementation = _plant_impl,
    attrs = {
        "src": attr.label(allow_single_file = True),
        "substitutions": attr.string_dict(),
    },
)

def _defines(name_max):
    return ["NAME_MAX_LEN=%d" % name_max]

def _harness(name, source, defines, overrides, deps = [], keep = None):
    cc_library(
        name = name + "_lib",
        srcs = [source],
        hdrs = ["harness_common.h"],
        local_defines = defines,
        deps = [
            ":crucible",
            ":expectations",
            ":row_shapes_lib",
            "//fusewire:fuse_wire",
            "//fusewire:linux_uapi_fuse",
            "//bedrock:span_of",
            "//tools/fuse_extract:decoder_reference_lib",
            "@absl//absl/status:statusor",
            "@llvm-raw//:c++_proof",
        ] + deps,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    bitcode(
        name = name + "_bc",
        dep = ":" + name + "_lib",
        overrides = [":stubs"] + overrides,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    crux_module(name + "_module", ":" + name + "_bc")
    crux_run(name + "_crux", ":" + name + "_module", keep = keep)

def proof_shape(
        name,
        source,
        opcode = None,
        defines = [],
        name_max = 8,
        vacuity = True,
        deps = []):
    """A shape proved: `source` for the opcode, one run, any length it needs.

    `opcode` is the FUSE_ name of the one opcode the shape proves: the harness
    gets it as OPCODE, so the name here and the harness's are one, and the
    completeness test of shapes_test.cc reads it; none for a shape of the
    header. Unless `vacuity` is false, two more runs of the harness, one with
    `check(false)` on the accepting side and one on the refusing side (of an
    answer's header: a success and an error), are
    tests that must find them: a proof with no message on a side is no proof.
    """
    all_defines = _defines(name_max) + defines
    if opcode:
        all_defines = all_defines + ["OPCODE=" + opcode]
    _harness(name, source, all_defines, [], deps)
    cc_test(
        name = name + "_proof_test",
        size = "small",
        timeout = "short",
        args = ["valid", "$(rootpath :%s_crux.txt)" % name],
        data = [":" + name + "_crux.txt"],
        deps = [":verdict_main_lib"],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    if vacuity:
        for side in ["accept", "refuse"]:
            vacuous = "%s_vacuity_%s" % (name, side)
            _harness(
                vacuous,
                source,
                all_defines + ["VACUITY_%s=1" % side.upper()],
                [],
                deps,
            )
            cc_test(
                name = vacuous + "_test",
                size = "small",
                timeout = "short",
                        args = [
                    "found",
                    "$(rootpath :%s_crux.txt)" % vacuous,
                    "vacuity-" + side,
                ],
                data = [":" + vacuous + "_crux.txt"],
                deps = [":verdict_main_lib"],
                target_compatible_with = HOST_ONLY_COMPATIBLE,
            )

def _kept(what):
    # crux prints its whole memory for each such find (crux_run's `keep`).
    return what if what in ["memory", "memory-store"] else None

def canary(
        name,
        shape_source,
        plant,
        src,
        defines = [],
        name_max = 8,
        mode = "found",
        what = "",
        deps = []):
    """A shape's harness run over a fuse_wire.cc with one break planted.

    `plant` is the dict of substitutions in `src` (//fusewire:fuse_wire.cc). The
    test is green only if the tool disproves the check `what` names (the tag
    of a `check` of the harness, or text of the tool's output).
    """
    plant_source(
        name = name + "_plant",
        src = src,
        substitutions = plant,
    )
    cc_library(
        name = name + "_plant_lib",
        srcs = [":" + name + "_plant"],
        deps = ["//fusewire:fuse_wire", "//bedrock:status"] + deps,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    _harness(
        name,
        shape_source,
        _defines(name_max) + defines,
        [":" + name + "_plant_lib"],
        deps,
        # A run that prints its whole memory for each find keeps the lines the
        # verdict reads (crux_run).
        keep = _kept(what),
    )
    cc_test(
        name = name + "_canary_test",
        size = "small",
        timeout = "short",
        args = [mode, "$(rootpath :%s_crux.txt)" % name] +
               ([what] if what else []),
        data = [":" + name + "_crux.txt"],
        deps = [":verdict_main_lib"],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )

def verdict_test(name, run, args):
    """Judges the output of the crux_run of `run` (verdict_main's arguments)."""
    cc_test(
        name = name,
        size = "small",
        timeout = "short",
        args = [args[0], "$(rootpath :%s_crux.txt)" % run] + args[1:],
        data = [":" + run + "_crux.txt"],
        deps = [":verdict_main_lib"],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )

def call_run(
        name,
        source,
        defines = [],
        stubs = [],
        plants = [],
        keep = None,
        last = [],
        not_inlined = [],
        config = None,
        deps = []):
    cc_library(
        name = name + "_lib",
        srcs = [source],
        local_defines = defines,
        deps = [
            ":io_ghost",
            "//dcfs:as_caller",
            "//dcfs:backing",
            "//bedrock:capability_set",
            "//bedrock:credentials",
            "//fusewire:init_choice",
            "//bedrock:syscalls",
            "@absl//absl/status",
            "@absl//absl/status:statusor",
            "@llvm-raw//:c++_proof",
        ] + deps,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    bitcode(
        name = name + "_bc",
        dep = ":" + name + "_lib",
        overrides = [":stubs", ":io_stubs"] + stubs,
        only_needed = True,
        last = last,
        not_inlined = not_inlined,
        plants = plants,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    crux_module(name + "_module", ":" + name + "_bc", extract = False)
    crux_run(
        name + "_crux",
        ":" + name + "_module",
        keep = keep,
        strategy = "always-merge",
        config = config,
    )

def call_proof(
        name,
        source,
        plants,
        src,
        defines = [],
        stubs = [],
        replaced = [],
        last = [],
        not_inlined = [],
        config = None,
        deps = []):
    """A function that makes system calls, proved as it is (`source` says what).

    Tests: `NAME_proof_test`; `NAME_vacuity_accept_test` and `_refuse_test`,
    green only if crux finds an answer that is OK and one that is an error; and
    for each of `plants`, a break in `src` (a file of //dcfs) that crux must
    find: its name, what the disproved check is named, the text and what is put
    in its place; and `NAME_replaced_names_test`: the stubs replace of dcfs's
    code what replaced_names.txt says, and nothing else.

    `stubs` are the libraries linked over dcfs's beside io_stubs, and `replaced`
    the symbols that those define. `last` are the ones that replace a stub of
    stubs.cc or io_stubs.cc. `not_inlined` are those of `replaced` that dcfs's
    own file calls (bitcode.bzl). `config` is crux_run's. `deps` are what
    `source` needs beside what every one does.
    """
    for function in not_inlined:
        # A misspelt one is ignored by clang; replaced_names checks `replaced`.
        if function not in replaced:
            fail("%s: %s is in not_inlined, not in replaced" % (name, function))
    call_run(
        name,
        source,
        defines,
        stubs,
        last = last,
        not_inlined = not_inlined,
        config = config,
        deps = deps,
    )
    verdict_test(name + "_proof_test", name, ["merged"])
    replaced_names(name + "_replaced", ":" + name + "_bc")
    cc_test(
        name = name + "_replaced_names_test",
        size = "small",
        timeout = "short",
        data = [":" + name + "_replaced.txt", "replaced_names.txt"],
        env = {
            "BESIDE": " ".join(replaced),
            "REPLACED": "$(rootpath :%s_replaced.txt)" % name,
            "WRITTEN": "$(rootpath replaced_names.txt)",
        },
        deps = [":replaced_names_test_lib"],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    for side in ["accept", "refuse"]:
        run = "%s_vacuity_%s" % (name, side)
        call_run(
            run,
            source,
            defines + ["VACUITY_" + side.upper()],
            stubs,
            last = last,
            not_inlined = not_inlined,
            config = config,
            deps = deps,
        )
        verdict_test(run + "_test", run, ["found", "vacuity-" + side])
    for plant, what, old, new in plants:
        run = "%s_plant_%s" % (name, plant)
        plant_source(
            name = run + "_plant",
            src = "//dcfs:" + src,
            substitutions = {old: new},
        )
        cc_library(
            name = run + "_plant_lib",
            srcs = [":" + run + "_plant"],
            deps = ["//dcfs:" + src.removesuffix(".cc")],
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
        call_run(
            run,
            source,
            defines,
            stubs,
            [":" + run + "_plant_lib"],
            # As in canary.
            keep = _kept(what),
            last = last,
            not_inlined = not_inlined,
            config = config,
            deps = deps,
        )
        verdict_test(run + "_canary_test", run, ["found", what])

def heap_canaries(config = None):
    """That crux with `config` (crux_run's) finds an access after an allocation.

    A proof whose `config` has none does not load (crux_run); config = None is
    for the flags of the proofs without one. (proof_only/harness_heap.cc)
    """
    name = heap_name(config)
    for length, define in [("", []), ("_any_length", ["ANY_LENGTH"])]:
        inside = name + "_read_inside" + length
        call_run(
            inside,
            "proof_only/harness_heap.cc",
            define,
            config = config,
        )
        verdict_test(inside + "_proof_test", inside, ["merged"])
        for access, what in [("read", "memory"), ("write", "memory-store")]:
            outside = name + "_" + access + "_outside" + length
            call_run(
                outside,
                "proof_only/harness_heap.cc",
                define + [access.upper() + "_OUTSIDE"],
                keep = what,
                config = config,
            )
            verdict_test(outside + "_canary_test", outside, ["found", what])
