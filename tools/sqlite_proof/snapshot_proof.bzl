# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Proofs over the real SQLite, from a setup that ran natively.

`snapshot_proof` builds the harness with dcfs's code, SQLite and the stand-ins
of proof_only/ as one module, runs its setup natively three times
(snapshot_text.h says why), and gives crux-llvm the module with the memory the
setup left. Its tests are those of //tools/parser_proof:proofs.bzl: the proof,
the vacuity runs and one canary for each planted break.
"""

load("@bazel_skylib//rules:copy_file.bzl", "copy_file")
load("@bedrock//bedrock/proof:bitcode.bzl", "NOT_BUILT_NATIVELY", "bitcode")
load("@bedrock//bedrock/proof:crux.bzl", "TARGETS", "crux_module", "crux_run")
load("@bedrock//bedrock/proof:verdict_test.bzl", "plant_source", "verdict_test")
load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_library")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

# SQLite's code as it is written, not as -O2 leaves it: that joins fields into
# wider loads, and works out addresses outside of an object ahead of the check
# that they are inside, which crux refuses. The flags are after bitcode.bzl's.
SQLITE_COPTS = [
    "-O1",
    "-Xclang",
    "-disable-llvm-passes",
    "-gline-tables-only",
    "-w",
    # Where sqlite3.c's own headers are, for a planted copy of it.
    "-iquote",
    Label("@sqlite//:sqlite3.c").workspace_root,
]

# The header that the patches of SQLite add (third_party/sqlite) and that
# sqlite3.c includes.
SQLITE_HEADERS = ["@sqlite//:sqlite3_wal_header.h"]

# A loop of a stand-in is no call of the function that it stands for, and it
# compares no two addresses to see if it can take many bytes at a time.
STUB_COPTS = [
    "-fno-builtin",
    "-fno-vectorize",
    "-fno-slp-vectorize",
]

# The setup's runs: what new memory is filled with. No two are the same modulo
# 16, which is what puts their blocks at other offsets (native_half.cc).
_FILLS = ["0", "90", "165"]

# What the linker does not replace: bedrock's sqlite.cc's own function
# (status_stubs.cc), and one of absl's whose variable, which the setup has,
# would go with it (log_line_stubs.cc).
_REPLACED = [
    "_ZN7bedrock7sqlite312_GLOBAL__N_116MakeSqliteStatusEiNSt3__" +
    "117basic_string_viewIcNS2_11char_traitsIcEEEE=" +
    "proof_sqlite_status",
    "_ZN4absl12lts_2026081712log_internal10LogMessage5FlushEv=proof_log_flush",
]

_TOOLS = {
    "_" + tool.replace("-", "_"): attr.label(
        default = "@dcfs_llvm//:bin/" + tool,
        executable = True,
        cfg = "exec",
        allow_single_file = True,
    )
    for tool in ["clang", "llvm-as", "llvm-dis", "llvm-link"]
} | {
    "_bin": attr.label(default = "@dcfs_llvm//:bin", cfg = "exec"),
    "_lib": attr.label(default = "@dcfs_llvm//:lib", cfg = "exec"),
    "_prepare": attr.label(
        default = ":prepare_module",
        executable = True,
        cfg = "exec",
    ),
}

def _llvm(ctx, tool, out, arguments, inputs):
    ctx.actions.run(
        executable = getattr(ctx.executable, "_" + tool),
        arguments = ["-o", out.path] + arguments,
        inputs = inputs,
        outputs = [out],
        tools = [
            ctx.attr._bin[DefaultInfo].files,
            ctx.attr._lib[DefaultInfo].files,
        ],
        mnemonic = "ProofModule",
    )

def _prepare(ctx, mode, module, out, inputs, others = []):
    ctx.actions.run(
        executable = ctx.executable._prepare,
        arguments = [mode, module.path, out.path] +
                    [file.path for file in inputs] + others,
        inputs = [module] + inputs,
        outputs = [out],
        mnemonic = "ProofModule",
    )

_ProofTextInfo = provider(
    "The two halves of a proof, as text.",
    fields = {
        "proof": "the module of the proof, before the setup's memory is in it",
        "setup": "the module whose setup runs natively",
    },
)

def _proof_text_impl(ctx):
    def file(suffix):
        return ctx.actions.declare_file(ctx.label.name + suffix)

    bc = ctx.file.bc
    setup = file("_setup.ll")
    _llvm(ctx, "llvm_dis", setup, [bc.path], [bc])
    native = file("_native.ll")
    _prepare(ctx, "native", setup, native, [])
    object = file("_native.o")
    _llvm(
        ctx,
        "clang",
        object,
        ["-O0", "-fPIC", "-c", native.path],
        [native],
    )

    # The proof's module is the setup's, so that each global keeps its name,
    # with the replacements, and what those need.
    over = [
        file
        for target in ctx.attr.replacements
        for file in target[OutputGroupInfo].roots.to_list()
    ]
    replaced = file("_replaced.bc")
    arguments = [bc.path]
    for one in over:
        arguments += ["--override", one.path]
    _llvm(ctx, "llvm_link", replaced, arguments, [bc] + over)
    all = ctx.attr.bc[OutputGroupInfo].all.to_list()[0]
    whole = file("_whole.bc")
    _llvm(
        ctx,
        "llvm_link",
        whole,
        ["--only-needed", replaced.path, all.path],
        [replaced, all],
    )
    proof = file("_proof.ll")
    _llvm(ctx, "llvm_dis", proof, [whole.path], [whole])
    return [
        DefaultInfo(files = depset([object])),
        _ProofTextInfo(proof = proof, setup = setup),
    ]

# The native half of the harness `bc` (a bitcode of only_needed), as an object,
# and the text of both.
_proof_text = rule(
    implementation = _proof_text_impl,
    attrs = _TOOLS | {
        "bc": attr.label(allow_single_file = True),
        "replacements": attr.label_list(),
    },
)

def _proof_module_impl(ctx):
    text = ctx.attr.text[_ProofTextInfo]
    dumps = []
    for fill in _FILLS:
        dump = ctx.actions.declare_file(ctx.label.name + ".dump" + fill)
        ctx.actions.run(
            executable = ctx.executable._captured_run,
            arguments = [
                "--output=" + dump.path,
                "--",
                ctx.executable.native.path,
                fill,
            ],
            outputs = [dump],
            tools = [ctx.attr.native[DefaultInfo].files_to_run],
            mnemonic = "ProofSetup",
        )
        dumps.append(dump)
    started = ctx.actions.declare_file(ctx.label.name + ".ll")
    _prepare(
        ctx,
        "proof",
        text.proof,
        started,
        [text.setup] + dumps,
        _REPLACED,
    )
    out = ctx.actions.declare_file(ctx.label.name + ".bc")
    _llvm(ctx, "llvm_as", out, [started.path], [started])
    return [DefaultInfo(files = depset([out]))]

# The module of the proof: its half of `text`, started from what the runs of
# `native` left.
_proof_module = rule(
    implementation = _proof_module_impl,
    attrs = _TOOLS | {
        "native": attr.label(executable = True, cfg = "target"),
        "_captured_run": attr.label(
            default = "//tools:captured_run",
            executable = True,
            cfg = "exec",
        ),
        "text": attr.label(providers = [_ProofTextInfo]),
    },
)

def replacement(name, lib):
    """The functions of `lib` alone, to be linked over those of the setup."""
    bitcode(
        name = name,
        dep = lib,
        only_needed = True,
        # All of it does not link: only its part `roots` is asked for.
        tags = ["manual"],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )

def _snapshot_module(name):
    """The module of the proof, NAME_module, from the harness NAME_bc."""
    _proof_text(
        name = name + "_text",
        bc = ":" + name + "_bc",
        replacements = [
            ":status_replacement",
            ":log_replacement",
            ":log_line_replacement",
        ],
        target_compatible_with = TARGETS + HOST_ONLY_COMPATIBLE,
    )
    cc_binary(
        name = name + "_native",
        srcs = ["proof_only/native_half.cc", ":" + name + "_text"],
        # The module has what it needs of libc++ and absl; the first stays.
        linkopts = ["-Wl,-z,muldefs"],
        deps = [
            ":heap_block",
            "@bedrock//bedrock:span_of",
            "@bedrock//bedrock/proof:crucible",
            "@absl//absl/base:nullability",
            "@absl//absl/strings",
            "@absl//absl/strings:str_format",
        ],
        target_compatible_with = TARGETS + HOST_ONLY_COMPATIBLE,
    )
    _proof_module(
        name = name + "_started",
        native = ":" + name + "_native",
        text = ":" + name + "_text",
        target_compatible_with = TARGETS + HOST_ONLY_COMPATIBLE,
    )
    crux_module(
        name + "_module",
        ":" + name + "_started",
        extract = False,
        ready = True,
    )

# The canaries in which another check than the one they name fails first: these
# run to their end. Every other run that is to find something ends at its first
# find (crux_run's stop_at_first), which must then be the one named.
_FOUND_LATER = [
    "clear_dirty_plant_a_changed_file_cleared",
    "clear_dirty_plant_a_changing_file_cleared",
    "clear_dirty_plant_a_file_open_before_cleared",
    "clear_dirty_plant_an_open_file_cleared",
    "clear_dirty_plant_cleared_though_forgotten",
    "delete_inode_plant_its_hold_kept",
    "fill_xattrs_plant_a_failure_passed_over",
    "invalidate_inode_plant_a_row_kept",
    "mark_dirty_plant_as_an_unseen_store",
    "mark_held_copied_plant_the_copy_dropped",
    "mark_sync_failed_plant_another_one_marked",
    "mark_unseen_store_plant_as_a_mutation",
    "mark_written_held_copied_plant_the_copy_left",
    "mark_written_held_plant_a_copy_made",
    "read_transaction_fails_plant_a_read_is_a_write",
    "read_transaction_fails_plant_not_out_of_it",
    "set_negative_cached_plant_another_name_forgotten",
    "set_negative_fails_plant_an_error_of_its_own",
    "set_negative_fails_plant_another_name_forgotten",
    "set_negative_plant_a_name_written_as_another",
    "transaction_fails_plant_a_failed_commit_is_done",
    "transaction_fails_plant_a_failed_read_is_done",
    "upsert_root_reused_plant_the_other_stays",
]

# Every local variable of dcfs is written at its start, with a pattern.
_FILL_LOCALS = ["-ftrivial-auto-var-init=pattern"]

def _run(
        name,
        source,
        memory_mb,
        defines = [],
        deps = [],
        plants = [],
        sqlite = ":sqlite",
        asserts = True,
        fill_locals = False,
        stop_at_first = False,
        overrides = []):
    cc_library(
        name = name + "_lib",
        srcs = [source],
        local_defines = defines,
        deps = [
            ":cache_world",
            ":os_ghost",
            "//dcfs:context",
            "//dcfs:metadata_cache",
            "//dcfs:migrate",
            "@bedrock//bedrock/proof:crucible",
            "@absl//absl/base:nullability",
            "@absl//absl/status",
            "@absl//absl/status:statusor",
            "@llvm-raw//:c++_proof",
        ] + deps,
        tags = NOT_BUILT_NATIVELY,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    bitcode(
        name = name + "_bc",
        dep = ":" + name + "_lib",
        asserts = asserts,
        overrides = [":cache_world", ":heap", ":os_stubs", sqlite] +
                    overrides,
        flags = _FILL_LOCALS if fill_locals else [],
        only_needed = True,
        plants = plants,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    _snapshot_module(name)
    crux_run(
        name + "_crux",
        ":" + name + "_module",
        config = "crux.conf",
        stop_at_first = stop_at_first,
        tags = ["resources:memory:%d" % memory_mb],
    )

def snapshot_proof(
        name,
        source,
        memory_mb,
        vacuity,
        defines = [],
        plants = [],
        deps = [],
        asserts = True,
        fill_locals = False,
        overrides = []):
    """`source` proved: NAME_proof_test, and that the proof can fail.

    `memory_mb` is what one run of crux takes (its .measure), for Bazel not to
    start more than fit. `defines` are of `source`, for one that has several
    runs. `vacuity` are the sides (accept, refuse) that `source` can be asked to
    refute; `plants` the breaks crux must find: a name, what the disproved check
    is named, the file, the text and what is put in its place. The file is one
    of //dcfs, or SQLite's: of a copy, compiled for this one run. `deps` are
    what `source` includes beside what every one does.

    Without `asserts` dcfs's code is a release's, with NDEBUG (bitcode.bzl): for
    a function that uses absl's B-tree, as in //tools/parser_proof:proofs.bzl.

    With `fill_locals` dcfs's local variables are written before their first
    use, so that a read of one that was not is no error: for a function that
    moves a string so short that it has its bytes in itself. libc++ moves all
    of them, also those after its end, which crux takes for a mistake.

    `overrides` are stand-ins beside those that every proof has, in the setup
    too: //tools/parser_proof:mutex_stubs, for a function that takes a lock.
    """
    _run(
        name,
        source,
        memory_mb,
        defines,
        deps,
        asserts = asserts,
        fill_locals = fill_locals,
        overrides = overrides,
    )
    verdict_test(name + "_proof_test", name, ["valid"])
    for side in vacuity:
        run = "%s_vacuity_%s" % (name, side)
        _run(
            run,
            source,
            memory_mb,
            defines + ["VACUITY_" + side.upper()],
            deps,
            asserts = asserts,
            fill_locals = fill_locals,
            overrides = overrides,
            stop_at_first = True,
        )
        verdict_test(run + "_test", run, ["found", "vacuity-" + side])
    for plant, what, src, old, new in plants:
        run = "%s_plant_%s" % (name, plant)
        of_sqlite = src == "@sqlite//:sqlite3.c"
        plant_source(
            name = run + "_plant",
            src = src,
            substitutions = {old: new},
        )
        if of_sqlite:
            copy_file(
                name = run + "_plant_c",
                src = ":" + run + "_plant",
                out = run + "_plant.c",
                # A link: a copy would run cp of the machine.
                allow_symlink = True,
            )
            cc_library(
                name = run + "_plant_lib",
                srcs = [run + "_plant.c"],
                textual_hdrs = SQLITE_HEADERS,
                copts = SQLITE_COPTS,
                tags = NOT_BUILT_NATIVELY,
                target_compatible_with = HOST_ONLY_COMPATIBLE,
            )
            _run(
                run,
                source,
                memory_mb,
                defines,
                deps,
                sqlite = ":" + run + "_plant_lib",
                asserts = asserts,
                fill_locals = fill_locals,
                overrides = overrides,
                stop_at_first = run not in _FOUND_LATER,
            )
        else:
            cc_library(
                name = run + "_plant_lib",
                srcs = [":" + run + "_plant"],
                deps = [src.removesuffix(".cc")],
                # The file that it is a copy of is checked in its own
                # library, whose deps are not known here.
                features = ["-layering_check"],
                tags = NOT_BUILT_NATIVELY,
                target_compatible_with = HOST_ONLY_COMPATIBLE,
            )
            _run(
                run,
                source,
                memory_mb,
                defines,
                deps,
                plants = [":" + run + "_plant_lib"],
                asserts = asserts,
                fill_locals = fill_locals,
                overrides = overrides,
                stop_at_first = run not in _FOUND_LATER,
            )
        verdict_test(run + "_canary_test", run, ["found", what])
