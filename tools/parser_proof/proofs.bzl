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
load("@bedrock//bedrock/proof:bitcode.bzl", "NOT_BUILT_NATIVELY", "bitcode", "replaced_names")
load("@bedrock//bedrock/proof:crux.bzl", "crux_module", "crux_run", "heap_name")
load("@bedrock//bedrock/proof:proved_test.bzl", "body_checks", "entry_of")
load("@bedrock//bedrock/proof:verdict_test.bzl", "plant_source", "verdict_test")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

def _defines(name_max):
    return ["NAME_MAX_LEN=%d" % name_max]

def _harness(name, source, defines, overrides, deps = [], keep = None):
    cc_library(
        name = name + "_lib",
        srcs = [source],
        hdrs = ["harness_common.h"],
        local_defines = defines,
        deps = [
            "@bedrock//bedrock/proof:crucible",
            ":expectations",
            ":row_shapes_lib",
            "//fusewire:fuse_wire",
            "//fusewire:linux_uapi_fuse",
            "@bedrock//bedrock:span_of",
            "//tools/fuse_extract:decoder_reference_lib",
            "@absl//absl/status:statusor",
            "@llvm-raw//:c++_proof",
        ] + deps,
        tags = NOT_BUILT_NATIVELY,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    bitcode(
        name = name + "_bc",
        dep = ":" + name + "_lib",
        overrides = ["@bedrock//bedrock/proof:stubs"] + overrides,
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
    verdict_test(name + "_proof_test", name, ["valid"])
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
            verdict_test(
                vacuous + "_test",
                vacuous,
                ["found", "vacuity-" + side],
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
        deps = ["//fusewire:fuse_wire", "@bedrock//bedrock:status"] + deps,
        tags = NOT_BUILT_NATIVELY,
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
    verdict_test(
        name + "_canary_test",
        name,
        [mode] + ([what] if what else []),
    )

# What the harness of a function that makes system calls needs.
_DCFS_DEPS = [
    "//dcfs:as_caller",
    "//dcfs:backing",
    "@bedrock//bedrock:capability_set",
    "@bedrock//bedrock:credentials",
    "//fusewire:init_choice",
    "@bedrock//bedrock:syscalls",
    "@absl//absl/status",
    "@absl//absl/status:statusor",
]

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
        rewrite = [],
        flags = [],
        base_deps = _DCFS_DEPS,
        deps = [],
        asserts = True,
        strategy = "always-merge",
        stop_at_first = False,
        test = None):
    """One run of crux on `source`: its main, or the body of `test`.

    `test` is the "Suite.Name" of a PROVED_TEST or a PROOF.
    """
    if test:
        defines = defines + ["BEDROCK_PROOF"]
        stubs = stubs + ["@bedrock//bedrock/proof:proved_test_stubs"]
    cc_library(
        name = name + "_lib",
        srcs = [source],
        local_defines = defines,
        deps = [
            Label(":io_ghost"),
            "@llvm-raw//:c++_proof",
        ] + base_deps + deps,
        tags = NOT_BUILT_NATIVELY,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    bitcode(
        name = name + "_bc",
        dep = ":" + name + "_lib",
        overrides = ["@bedrock//bedrock/proof:stubs", Label(":io_stubs")] + stubs,
        only_needed = True,
        last = last,
        not_inlined = not_inlined,
        asserts = asserts,
        flags = flags,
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
        config = config,
        stop_at_first = stop_at_first,
        entry = entry_of(test) if test else None,
    )

def _proved_header(path):
    return ["PROVED_HEADER=\\\"%s\\\"" % path]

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
        rewrite = [],
        flags = [],
        asserts = True,
        strategy = "always-merge",
        stop_at_first = False,
        deps = [],
        test = None,
        sometimes = []):
    """A function that makes system calls, proved as it is (`source` says what).

    Tests: `NAME_proof_test`; `NAME_vacuity_accept_test` and `_refuse_test`,
    green only if crux finds an answer that is OK and one that is an error; and
    for each of `plants`, a break in `src` (a file of //dcfs; `source` includes
    a header as PROVED_HEADER) that crux must find: its name, what the disproved
    check is named, the text, what is put in its place and, if it is in another
    file than `src`, that file (one that is not a header); and
    `NAME_replaced_names_test`: the stubs replace of dcfs's code what
    replaced_names.txt and the engine's stubs_replaced_names.txt say, and
    nothing else.

    `stubs` are the libraries linked over dcfs's beside io_stubs, and `replaced`
    the symbols that those define. `last` are the ones that replace a stub of
    stubs.cc or io_stubs.cc. `not_inlined` are those of `replaced` that dcfs's
    own file calls (bitcode.bzl). `config` is crux_run's and `rewrite`
    crux_module's (crux.bzl); `flags` are more of the compiler's (bitcode.bzl).
    `deps` are what `source` needs beside what every
    one does.

    Without `asserts` the code is a release's, with NDEBUG (bitcode.bzl): for a
    function that uses absl's B-tree, whose asserts mask pointers, which crux
    cannot do.

    `strategy` is crux_run's: split-dfs for a variant that crux cannot destroy
    unless it knows what is in it. With `stop_at_first` the canaries and the
    vacuity runs end at their first find, which must then be the one named.

    `test` is the "Suite.Name" of a PROVED_TEST or a PROOF of `source`
    (bedrock/proof/proved_test.h), a test that is built here a second time; its
    checks are named by their text, and each of `sometimes`, the text of its
    SOMETIMES, takes the place of the two vacuity tests. The cc_test of `source`
    depends on NAME_named (bedrock's proved_test.bzl, body_checks).
    """
    for function in not_inlined:
        # A misspelt one is ignored by clang; replaced_names checks `replaced`.
        if function not in replaced:
            fail("%s: %s is in not_inlined, not in replaced" % (name, function))
    if test and not sometimes:
        fail("no `sometimes`: nothing says that the checks are reached")
    header = src.endswith(".h")
    as_it_is = defines
    if header:
        as_it_is = defines + _proved_header("dcfs/" + src)
    call_run(
        name,
        source,
        as_it_is,
        stubs,
        last = last,
        not_inlined = not_inlined,
        config = config,
        rewrite = rewrite,
        flags = flags,
        deps = deps,
        asserts = asserts,
        strategy = strategy,
        test = test,
    )
    proved = "merged" if strategy == "always-merge" else "valid"
    verdict_test(name + "_proof_test", name, [proved])
    replaced_names(name + "_replaced", ":" + name + "_bc")
    cc_test(
        name = name + "_replaced_names_test",
        size = "small",
        timeout = "short",
        data = [
            ":" + name + "_replaced.txt",
            "replaced_names.txt",
            "@bedrock//bedrock/proof:stubs_replaced_names.txt",
        ],
        env = {
            "BESIDE": " ".join(replaced + ([] if test else ["main"])),
            "REPLACED": "$(rootpath :%s_replaced.txt)" % name,
            "WRITTEN": "$(rootpath replaced_names.txt) " +
                       "$(rootpath @bedrock//bedrock/proof:stubs_replaced_names.txt)",
        },
        deps = [":replaced_names_test_lib"],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    if test:
        run = name + "_vacuity"
        call_run(
            run,
            source,
            defines + ["VACUITY"],
            stubs,
            last = last,
            not_inlined = not_inlined,
            config = config,
            rewrite = rewrite,
            flags = flags,
            deps = deps,
            asserts = asserts,
            strategy = strategy,
            test = test,
        )
        body_checks(
            name,
            test,
            ":%s_lib" % run,
            sometimes,
            visibility = ["//dcfs:__pkg__"],
        )
        for i, condition in enumerate(sometimes):
            verdict_test(
                "%s_%d_test" % (run, i),
                run,
                ["found", "'sometimes %s'" % condition],
            )
    for side in ["accept", "refuse"] if not test else []:
        run = "%s_vacuity_%s" % (name, side)
        call_run(
            run,
            source,
            as_it_is + ["VACUITY_" + side.upper()],
            stubs,
            last = last,
            not_inlined = not_inlined,
            config = config,
            rewrite = rewrite,
            flags = flags,
            deps = deps,
            asserts = asserts,
            strategy = strategy,
            stop_at_first = stop_at_first,
        )
        verdict_test(run + "_test", run, ["found", "vacuity-" + side])
    for fields in plants:
        plant, what, old, new = fields[:4]
        planted = fields[4] if len(fields) > 4 else src
        run = "%s_plant_%s" % (name, plant)
        plant_source(
            name = run + "_plant",
            src = "//dcfs:" + planted,
            substitutions = {old: new},
        )
        plant_lib = [":" + run + "_plant_lib"]
        cc_library(
            name = run + "_plant_lib",
            srcs = [] if header else [":" + run + "_plant"],
            textual_hdrs = [":" + run + "_plant"] if header else [],
            deps = ["//dcfs:" + planted.rsplit(".")[0]],
            tags = NOT_BUILT_NATIVELY,
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
        call_run(
            run,
            source,
            defines + (_proved_header(
                native.package_name() + "/" + run + "_plant.cc",
            ) if header else []),
            stubs,
            [] if header else plant_lib,
            # As in canary.
            keep = _kept(what),
            last = last,
            not_inlined = not_inlined,
            config = config,
            rewrite = rewrite,
            flags = flags,
            deps = deps + (plant_lib if header else []),
            asserts = asserts,
            strategy = strategy,
            stop_at_first = stop_at_first,
            test = test,
        )
        verdict_test(run + "_canary_test", run, ["found", what])

def outside_plants(name, src, dep, plants, **run):
    """Canaries of a call_proof for breaks in a file outside //dcfs.

    `src` is the file, `dep` its library, `plants` are as call_proof's, and
    `run` is what call_run needs to run the proof.
    """
    for plant, what, old, new in plants:
        own = "%s_plant_%s" % (name, plant)
        plant_source(
            name = own + "_plant",
            src = src,
            substitutions = {old: new},
        )
        cc_library(
            name = own + "_plant_lib",
            srcs = [":" + own + "_plant"],
            deps = [dep],
            tags = NOT_BUILT_NATIVELY,
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
        call_run(
            name = own,
            plants = [":" + own + "_plant_lib"],
            keep = _kept(what),
            **run
        )
        verdict_test(own + "_canary_test", own, ["found", what])

def heap_canaries(config = None):
    """That crux with `config` (crux_run's) finds an access after an allocation.

    A proof whose `config` has none does not load (crux_run); config = None is
    for the flags of the proofs without one. (proof_only/harness_heap.cc) They
    are the package's whose proof has the file, and what they are made of is
    this one's.
    """
    name = heap_name(config)
    harness = Label(":proof_only/harness_heap.cc")
    for length, define in [("", []), ("_any_length", ["ANY_LENGTH"])]:
        inside = name + "_read_inside" + length
        call_run(
            inside,
            harness,
            define,
            config = config,
            base_deps = [],
        )
        verdict_test(inside + "_proof_test", inside, ["merged"])
        for access, what in [("read", "memory"), ("write", "memory-store")]:
            outside = name + "_" + access + "_outside" + length
            call_run(
                outside,
                harness,
                define + [access.upper() + "_OUTSIDE"],
                keep = what,
                config = config,
                base_deps = [],
            )
            verdict_test(outside + "_canary_test", outside, ["found", what])
