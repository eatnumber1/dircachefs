# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A binary built as the release is, whatever the invocation.

`release_binary` forwards a binary whose whole dependency graph is built with
the release's settings: `-c opt` (no asserts), ThinLTO, the profile
//dcfs:main_fdo, which tells clang what runs often, and the features that
bedrock's toolchain has for a release. Only this rule's
binaries pay for it: tests and everything else keep the invocation's build.

The profile is recorded from the workload of
test/qemu/guest/profile_workload_test.cc and checked in as LLVM's text,
dcfs/main.proftext. A function that changed since is compiled without its part
of the profile, so an old profile costs speed, never correctness. To record it
again, after an upgrade of the compiler or a rewrite of the request path:

    tools/bazel coverage --config=record_profile \\
        //test/qemu:profile_recording_test
    tools/bazel run @dcfs_llvm//:bin/llvm-profdata -- merge --sparse --text \\
        -o $PWD/dcfs/main.proftext PROFRAW/merged.profdata

PROFRAW is test.outputs/profraw in the test's directory of the coverage run's
testlogs.
"""

load(
    "@bedrock//third_party/llvm/features:release_features.bzl",
    "RELEASE_FEATURES",
)

_COMPILATION_MODE = "//command_line_option:compilation_mode"
_COVERAGE = "//command_line_option:collect_code_coverage"
_COPT = "//command_line_option:copt"
_FEATURES = "//command_line_option:features"
_FDO = "//command_line_option:fdo_profile"
_LINKOPT = "//command_line_option:linkopt"

_LTO = "-flto=thin"

# What clang says of a function that the profile does not have or has as it
# was before a change: expected of a checked-in profile, and no fault.
_NO_STALE_PROFILE_WARNINGS = [
    "-Wno-profile-instr-missing",
    "-Wno-profile-instr-out-of-date",
    "-Wno-profile-instr-unprofiled",
]

ReleaseBuildInfo = provider(
    doc = "How the forwarded binary was built.",
    fields = {
        "compiles": "list of the command lines that compiled its own sources",
        "linkopts": "list of the --linkopt values",
    },
)

def _release_impl(settings, _attr):
    return {
        _COMPILATION_MODE: "opt",
        # Bazel refuses a profile in a coverage build, whose counters would not
        # be the release's code anyway.
        _COVERAGE: False,
        _COPT: settings[_COPT] + [_LTO] + _NO_STALE_PROFILE_WARNINGS,
        _FDO: Label("//dcfs:main_fdo"),
        _FEATURES: settings[_FEATURES] + RELEASE_FEATURES,
        _LINKOPT: settings[_LINKOPT] + [_LTO],
    }

_release = transition(
    implementation = _release_impl,
    inputs = [_COPT, _FEATURES, _LINKOPT],
    outputs = [_COMPILATION_MODE, _COPT, _COVERAGE, _FDO, _FEATURES, _LINKOPT],
)

def _build_info_impl(target, ctx):
    return [ReleaseBuildInfo(
        compiles = [
            a.argv
            for a in target.actions
            if a.mnemonic == "CppCompile"
        ],
        linkopts = ctx.fragments.cpp.linkopts,
    )]

# Read by //tools:release_build_test; an aspect, because it sees the
# configuration of the binary, which the rule itself is not in.
_build_info = aspect(
    implementation = _build_info_impl,
    fragments = ["cpp"],
)

def _release_binary_impl(ctx):
    binary = ctx.attr.binary[0][DefaultInfo].files.to_list()[0]
    out = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = out,
        target_file = binary,
        is_executable = True,
    )
    return [
        DefaultInfo(files = depset([out]), executable = out),
        ctx.attr.binary[0][ReleaseBuildInfo],
    ]

release_binary = rule(
    implementation = _release_binary_impl,
    attrs = {
        "binary": attr.label(
            aspects = [_build_info],
            cfg = _release,
            mandatory = True,
        ),
    },
    executable = True,
)
