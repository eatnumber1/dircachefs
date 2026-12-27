# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""llvm_library(name, dep): a dependency on a library of the LLVM overlay
(@llvm-project, MODULE.bazel `llvm_configure`) built with the overlay's
optional dependencies switched off.

The overlay would link zlib-ng, zstd and libpfm by default; the repository
has one copy of each library (docs/rules/style/one-copy-of-each-library.md),
so these settings turn them off. They are set by an outgoing transition and
not by flags in .bazelrc: a flag that names @llvm-project makes every command
load that repository first, so a command with nothing to do with LLVM would
fetch the source and run llvm_configure in an output base that has not done
so (third_party/llvm/README.md, "The source overlay").

The settings are the ones the overlay's BUILD files document, read at
llvmorg-23.1.8 (utils/bazel/llvm-project-overlay): `llvm_enable_zlib` and
`llvm_enable_zstd`, bool_flags of third-party/BUILD.bazel, and `pfm`,
llvm/BUILD.bazel's string_flag ("Usage: `--@llvm-project//llvm:pfm=<disable|
external|system>`").

How a transition is written is from https://bazel.build/extending/config
("User-defined transitions": `transition(implementation, inputs, outputs)`
attached to an attribute's `cfg`; "`ctx.attr` is forced to be a list" on a
transitioned attribute, hence `ctx.attr.dep[0]`).

The same transition builds LLVM without coverage instrumentation
(`_UNINSTRUMENTED`). Under `bazel coverage` the toolchain's `coverage`
feature adds -fprofile-instr-generate to every compilation, external
repositories included: rules_cc's configure_features turns the feature on
whenever `ctx.configuration.coverage_enabled`, and the flag_set of
unix_cc_toolchain_config.bzl's `coverage` feature has no condition on the
target. --instrumentation_filter (.bazelrc) only chooses which sources the
report lists. Measured on //tools/fuse_extract:analysis_test (aquery with
--config=coverage_build): every compile of clang's and LLVM's libraries had
-fprofile-instr-generate. With collect_code_coverage off for the library,
its compilations carry no profile instrumentation, and the code that links
it is measured as before. In every other build the setting is already off,
so the transition leaves their configuration unchanged.

It also turns on the toolchain's `no_dotd_file` feature (`_FEATURES`;
rules_cc, docs/features.md: "disabling `.d` file generating and parsing by
bazel"). Bazel downloads the dependency file of every compile it takes from a
remote cache, so each machine with an empty output base fetched LLVM's, about
400 MB. Bazel uses the file to rerun a compile only for the headers it read.
LLVM's headers change only with the pin, when nearly all of it compiles again
anyway. A compile still sees only the headers its target declares.
"""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

_SETTINGS = {
    "@llvm-project//third-party:llvm_enable_zlib": False,
    "@llvm-project//third-party:llvm_enable_zstd": False,
    "@llvm-project//llvm:pfm": "disable",
}

_UNINSTRUMENTED = {
    "//command_line_option:collect_code_coverage": False,
}

# The second is what Bazel makes `features` for the tools LLVM's build runs.
_FEATURES = [
    "//command_line_option:features",
    "//command_line_option:host_features",
]

def _without_optional_dependencies_impl(settings, attr):
    _ignore = attr
    out = dict(_SETTINGS)
    out.update(_UNINSTRUMENTED)
    for option in _FEATURES:
        out[option] = settings[option] + ["no_dotd_file"]
    return out

_without_optional_dependencies = transition(
    implementation = _without_optional_dependencies_impl,
    inputs = _FEATURES,
    outputs = list(_SETTINGS.keys()) + list(_UNINSTRUMENTED.keys()) + _FEATURES,
)

def _llvm_library_impl(ctx):
    dep = ctx.attr.dep[0]
    return [dep[CcInfo], DefaultInfo(files = dep[DefaultInfo].files)]

llvm_library = rule(
    implementation = _llvm_library_impl,
    attrs = {
        "dep": attr.label(
            cfg = _without_optional_dependencies,
            mandatory = True,
            providers = [CcInfo],
        ),
        "_allowlist_function_transition": attr.label(
            default = "@bazel_tools//tools/allowlists/function_transition_allowlist",
        ),
    },
    doc = "The cc library `dep` of @llvm-project, without zlib, zstd or libpfm.",
    provides = [CcInfo],
)
