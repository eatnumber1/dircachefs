# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""clang-tidy and clang-query over our C++ with the build's own flags (25.21).

`style_findings(name, targets)` applies an aspect to each cc_library,
cc_binary and cc_test in `targets` (only those targets, not their deps) and
runs, for every .cc file and for the headers of a target with no .cc file,

- clang-tidy with the checked-in //:.clang-tidy,
- clang-query with every matcher file of //tools/style_matchers:matchers, and
- clang-tidy again with cppcoreguidelines-macro-usage alone and nothing
  allowed (`.macros.txt`, 25.64): the macros it reports are the ones that
  need an allowance in tools/approved_macros.txt, and style_checks.py fails
  on an allowance the output does not show,

as ordinary Bazel actions: the pinned LLVM (@dcfs_llvm) is the tool, the
inputs are the file, its transitive headers and the toolchain's files, and
the flags are the compile action's, from cc_common (the toolchain's flags,
the --copt flags, the rule's copts, includes and defines). So the result is
sandboxed, hermetic and cached per file, and `bazel test --config=fast
//tools:style_checks_test` reruns only what a change touched.

The outputs are `<package>/_style/<target>/<file>.tidy.txt`, `.query.txt`
and `.macros.txt`; //tools:style_checks.py reads them (see its docstring). The
actions never fail on a finding: the test decides, against the allowlist
tools/style_checks_allow.txt.

Plan step 7.5 asked for an aspect that fails per target; this is the same
aspect with the verdict moved to the test, so that a finding in the
allowlist does not fail the build.
"""

load("@rules_cc//cc:action_names.bzl", "CPP_COMPILE_ACTION_NAME")
load("@rules_cc//cc:find_cc_toolchain.bzl", "find_cpp_toolchain", "use_cc_toolchain")
load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")
load("@rules_cc//cc:cc_library.bzl", "cc_library")
load(":refusals.bzl", "style_build_refusal", "style_constraint_refusal")

StyleInfo = provider(
    doc = "The clang-tidy and clang-query outputs of a target.",
    fields = {"outputs": "depset of File"},
)

# cppcoreguidelines-macro-usage with an AllowedRegexp that matches nothing and
# the options .clang-tidy gives it otherwise (25.64).
_MACRO_USAGE_CONFIG = json.encode({
    "Checks": "-*,cppcoreguidelines-macro-usage",
    "HeaderFilterRegex": "^(\\./)?(dcfs|tools|bench|test/qemu|third_party/(debian|linux|llvm|ltp|pynfs|xfstests))/",
    "CheckOptions": {
        "cppcoreguidelines-macro-usage.CheckCapsOnly": "false",
        "cppcoreguidelines-macro-usage.AllowedRegexp": "^$",
    },
})

_KINDS = ("cc_library", "cc_binary", "cc_test")

def compile_flags(ctx, target, cc_toolchain, feature_configuration):
    """The compile action's flags, without the source and output files (the
    tools take the source as an argument of their own)."""
    cc_ctx = target[CcInfo].compilation_context
    user_flags = (
        ctx.fragments.cpp.copts +
        ctx.fragments.cpp.cxxopts +
        [ctx.expand_make_variables("copts", c, {}) for c in ctx.rule.attr.copts]
    )
    variables = cc_common.create_compile_variables(
        feature_configuration = feature_configuration,
        cc_toolchain = cc_toolchain,
        user_compile_flags = user_flags,
        include_directories = cc_ctx.includes,
        quote_include_directories = cc_ctx.quote_includes,
        system_include_directories = cc_ctx.system_includes,
        framework_include_directories = cc_ctx.framework_includes,
        preprocessor_defines = depset(transitive = [cc_ctx.defines, cc_ctx.local_defines]),
    )
    flags = cc_common.get_memory_inefficient_command_line(
        feature_configuration = feature_configuration,
        action_name = CPP_COMPILE_ACTION_NAME,
        variables = variables,
    )
    return flags

def _tidy_action(ctx, source, flags, inputs, tools, output, config, mnemonic, message):
    """clang-tidy over `source` into `output`: it exits 1 for a finding and
    for a file it cannot parse (style_checks.py tells the two apart in the
    output); any other status is a crash."""
    ctx.actions.run_shell(
        outputs = [output],
        inputs = inputs,
        tools = tools,
        command = ('"$@" > %s 2>&1; status=$?; ' +
                   '[ $status -le 1 ] || exit $status') % output.path,
        arguments = [ctx.actions.args()
            .add(ctx.file._tidy)
            .add("--quiet")
            .add_all(config)
            .add(source)
            .add("--")
            .add_all(flags)],
        mnemonic = mnemonic,
        progress_message = "%s %s" % (message, source.short_path),
    )

def _aspect_impl(target, ctx):
    if ctx.rule.kind not in _KINDS:
        return [StyleInfo(outputs = depset())]
    cc_toolchain = find_cpp_toolchain(ctx)
    feature_configuration = cc_common.configure_features(
        ctx = ctx,
        cc_toolchain = cc_toolchain,
        requested_features = ctx.features,
        unsupported_features = ctx.disabled_features + ["layering_check", "module_maps", "parse_headers"],
    )
    hdrs = getattr(ctx.rule.files, "hdrs", [])  # a cc_binary has none
    srcs = [f for f in ctx.rule.files.srcs if f.extension == "cc"]
    headers = [] if srcs else [f for f in hdrs if f.extension == "h"]
    cc_ctx = target[CcInfo].compilation_context
    inputs = depset(
        ctx.rule.files.srcs + hdrs + ctx.files._matchers + [ctx.file._tidy_config],
        transitive = [cc_ctx.headers, cc_toolchain.all_files],
    )
    tools = depset(
        [ctx.file._tidy, ctx.file._query] + ctx.files._runtime,
    )
    flags = compile_flags(ctx, target, cc_toolchain, feature_configuration)
    script = []
    for m in ctx.files._matchers:
        script += ["-f", m.path]
    outputs = []
    groups = {}
    for source in srcs + headers:
        flags_of_source = ["-x", "c++-header"] + flags if source.extension == "h" else flags
        stem = "_style/%s/%s" % (ctx.label.name, source.short_path)
        query = ctx.actions.declare_file(stem + ".query.txt")

        # clang-query: one parse for every matcher. It exits 0 whatever it
        # matches; a file it cannot parse shows in the output, where
        # style_checks.py reports it.
        ctx.actions.run_shell(
            outputs = [query],
            inputs = inputs,
            tools = tools,
            command = '"$@" > %s 2>&1' % query.path,
            arguments = [ctx.actions.args()
                .add(ctx.file._query)
                .add_all(script)
                .add("--extra-arg=-fcaret-diagnostics-max-lines=1")
                .add("--extra-arg=-fdiagnostics-print-source-range-info")
                .add(source)
                .add("--")
                .add_all(flags_of_source)],
            mnemonic = "StyleQuery",
            progress_message = "clang-query %s" % source.short_path,
        )
        outputs.append(query)
        tu_outputs = [query]
        # The flags, one per line, for tools/style_fix.py: the same list the
        # two actions above take, so a fix runs under the build's own flags.
        flags_file = ctx.actions.declare_file(stem + ".flags.txt")
        ctx.actions.write(flags_file, "\n".join(flags_of_source) + "\n")
        outputs.append(flags_file)
        if ctx.attr.tidy == "yes":
            tidy = ctx.actions.declare_file(stem + ".tidy.txt")

            _tidy_action(
                ctx, source, flags_of_source, inputs, tools, tidy,
                ["--config-file", ctx.file._tidy_config], "StyleTidy", "clang-tidy")
            outputs.append(tidy)
            tu_outputs.append(tidy)

            # 25.64: macro-usage alone with nothing allowed, so
            # style_checks.py can tell which allowances of
            # tools/approved_macros.txt the check still needs.
            macros = ctx.actions.declare_file(stem + ".macros.txt")
            _tidy_action(
                ctx, source, flags_of_source, inputs, tools, macros,
                ["--config", _MACRO_USAGE_CONFIG], "StyleMacros", "macro-usage")
            outputs.append(macros)

        # One output group per translation unit, for tools/style_check.py:
        # `--output_groups=style_tu@<path>` runs this file's two tools and
        # nothing else of the target.
        groups["style_tu@" + source.short_path] = depset(tu_outputs)
    return [StyleInfo(outputs = depset(outputs)), OutputGroupInfo(**groups)]

style_aspect = aspect(
    implementation = _aspect_impl,
    attrs = {
        "tidy": attr.string(values = ["yes", "no"]),
        "_matchers": attr.label(
            default = "//tools/style_matchers:matchers",
            allow_files = True,
        ),
        "_query": attr.label(
            default = "@dcfs_llvm//:bin/clang-query",
            allow_single_file = True,
            cfg = "exec",
        ),
        "_runtime": attr.label_list(
            default = ["@dcfs_llvm//:runtime_libs"],
            allow_files = True,
            cfg = "exec",
        ),
        "_tidy": attr.label(
            default = "@dcfs_llvm//:bin/clang-tidy",
            allow_single_file = True,
            cfg = "exec",
        ),
        "_tidy_config": attr.label(
            default = "//:.clang-tidy",
            allow_single_file = True,
        ),
    },
    fragments = ["cpp"],
    toolchains = use_cc_toolchain(),
)

def _findings_impl(ctx):
    expected = ctx.actions.declare_file(ctx.label.name + ".expected.txt")
    ctx.actions.write(expected, "".join([l + "\n" for l in ctx.attr.expected]))
    targets = ctx.attr.targets
    outputs = depset(
        ctx.files.sources + [expected],
        transitive = [t[StyleInfo].outputs for t in targets],
    )
    return [DefaultInfo(files = outputs, runfiles = ctx.runfiles(transitive_files = outputs))]

style_findings = rule(
    implementation = _findings_impl,
    attrs = {
        "targets": attr.label_list(
            aspects = [style_aspect],
            mandatory = True,
            providers = [CcInfo],
        ),
        "tidy": attr.string(default = "yes", values = ["yes", "no"]),
        "expected": attr.string_list(
            doc = "`//pkg:target path` for each file of each C++ target " +
                  "of the package: tools/style_checks_test.py fails for " +
                  "one no output covers (25.21).",
        ),
        "sources": attr.label_list(
            allow_files = [".cc", ".h"],
            doc = "Every source and header of the package, for the NOLINT gate (25.30).",
        ),
    },
    doc = "The clang-tidy and clang-query outputs for each of `targets`, and the sources.",
)

def _build_of(name, compatible):
    """The build a target's `target_compatible_with` holds in: "" for the one
    the checks run in (a plain build, in which every select on the sanitizer
    and coverage settings takes its default arm), else "asan" or "ubsan".

    Args:
      name: the target's name.
      compatible: the target's non-empty `target_compatible_with` as
        existing_rules() returns it: a list, or a select, which prints as
        select({Label("//test/qemu:asan_build"): (),
                Label("//conditions:default"): (...)}). Only a select()
        one of whose arms has an empty value and is keyed
        //conditions:default (the plain build), @platforms//cpu:x86_64 (the
        CPU the checks run on), //test/qemu:asan_build or
        //test/qemu:ubsan_build is accepted: a list, or a select with no
        such arm, fails the loading of the package. An absent or empty
        attribute is not passed here: the target is analysed as it is.
    """
    text = str(compatible)
    if not text.startswith("select("):
        fail(style_constraint_refusal(name, text))
    arms = text.removeprefix("select({").removesuffix("})").split("): ")
    holds = [
        arm.split('"')[-2]
        for i, arm in enumerate(arms[:-1])
        if arms[i + 1].startswith("()")
    ]
    # The checks run on x86-64: a select on the CPU that holds there is the
    # plain build (the arm the other CPUs take is incompatible).
    if "//conditions:default" in holds or "@@platforms//cpu:x86_64" in holds:
        return ""
    for key, build in (
        ("//test/qemu:asan_build", "asan"),
        ("//test/qemu:ubsan_build", "ubsan"),
        ("//test/qemu:msan_build", "msan"),
    ):
        if key in holds:
            return build
    fail(style_build_refusal(name, text))

# What --config=asan and --config=ubsan (.bazelrc) pass the compiler: the
# `build:asan --copt` and `build:ubsan --copt` lines, in order.
# //tools:style_checks_self_check_test fails if this drifts from .bazelrc.
_SANITIZER_COPTS = {
    "asan": [
        "-fsanitize=address",
        "-DADDRESS_SANITIZER",
        "-O1",
        "-g",
        "-fno-omit-frame-pointer",
    ],
    "ubsan": [
        "-fsanitize=undefined",
        "-fsanitize=vptr",
        "-fno-sanitize-recover=all",
        "-O1",
        "-g",
        "-fno-omit-frame-pointer",
    ],
    # The `build:msan --copt` lines (tools/style_checks.py checks all three).
    "msan": [
        "-fsanitize=memory",
        "-fsanitize-memory-track-origins=2",
        "-DMEMORY_SANITIZER",
        "-O1",
        "-g",
        "-fno-omit-frame-pointer",
    ],
}

# The attributes of a C++ target that decide its compile action's flags and
# headers; a shadow copies them.
_SHADOW_ATTRS = (
    "srcs",
    "hdrs",
    "textual_hdrs",
    "deps",
    "implementation_deps",
    "copts",
    "defines",
    "local_defines",
    "includes",
    "include_prefix",
    "strip_include_prefix",
)

def _shadow(r, build):
    """A cc_library with the sources, dependencies and flags of the target
    `r` (as existing_rules() returns it) and no `target_compatible_with`: the
    aspect analyses that instead of the target, which Bazel would refuse to
    build in a configuration it is incompatible with (asan_runtime_test holds
    only under --config=asan). Not what the target's own features and linkopts
    say, which no compile action reads.

    These are analysis shadows for the style checks, not real build targets,
    but they are cc_libraries like any other: `bazel build //...` and the
    gate's AFTER compile them in a plain build, with the sanitizer's flags."""
    name = r["name"] + "_style_shadow"
    attrs = {a: r[a] for a in _SHADOW_ATTRS if r.get(a)}
    copts = attrs.get("copts", [])
    if type(copts) != "select":
        copts = list(copts)
    attrs["copts"] = _SANITIZER_COPTS[build] + copts

    # Its sanitizer flags would meet another sanitizer's -fsanitize= (clang
    # refuses address with memory): the checks run in the plain build.
    cc_library(
        name = name,
        testonly = True,
        target_compatible_with = select({
            Label("//test/qemu:msan_build"): ["@platforms//:incompatible"],
            Label("//test/qemu:asan_build"): (
                ["@platforms//:incompatible"] if build == "msan" else []
            ),
            Label("//test/qemu:ubsan_build"): (
                ["@platforms//:incompatible"] if build == "msan" else []
            ),
            "//conditions:default": [],
        }),
        **attrs
    )
    return ":" + name

def _path_of(label):
    """The workspace path of a source label of this package."""
    label = label.removeprefix(":").lstrip("@")
    if label.startswith("//"):
        label = label[2:].replace(":", "/")
        return label
    pkg = native.package_name()
    return pkg + "/" + label if pkg else label

def style_findings_here(name = "style_findings", tidy = "yes"):
    """style_findings over every C++ target declared above this call.

    Put it last in a BUILD file: it reads the targets of the package so far,
    so a target added later in the file is not covered. Every target is
    analysed whatever its `target_compatible_with`: Bazel refuses to build a
    target that depends on an incompatible one. A target whose constraint holds
    in the configuration the checks run in (every HOST_ONLY_* of
    test/qemu/host_only.bzl holds in a plain build) is analysed as it is. One
    that holds only elsewhere (asan_runtime_test, which needs --config=asan)
    is analysed through a `<name>_style_shadow` cc_library with its sources,
    deps and flags, the sanitizer's among them, and no constraint. A
    constraint of another shape fails the loading of the package. Left out is
    only:

    - a target with the same `srcs` (the same `hdrs`, if it has no `srcs`)
      as an earlier one (tools/style_checks_test.py checks the outputs cover
      its files): the fault-injection variants of a test build one
      source against different deps, and
      analysing it again would repeat the findings at the cost of minutes
      (dir_cache_fs_test.cc is 7800 lines, built into four targets).

    Args:
      name: the target's name.
      tidy: "yes" runs clang-tidy too, "no" only clang-query.
    """
    seen = {}
    targets = []
    sources = {}
    expected = []
    for r in native.existing_rules().values():
        if r["kind"] not in _KINDS:
            continue

        # Every file, whatever the target: the NOLINT gate reads them all, also
        # those of the targets left out below and header-only libraries.
        for f in list(r.get("srcs") or []) + list(r.get("hdrs") or []):
            if f.endswith((".cc", ".h")):
                sources[f] = True
        ccs = [f for f in r.get("srcs") or [] if f.endswith(".cc")]
        hs = [f for f in r.get("hdrs") or [] if f.endswith(".h")]
        label = "//%s:%s" % (native.package_name(), r["name"])
        literal = (".cc", ".h", ".c")
        if [f for f in r.get("srcs") or [] if not f.endswith(literal)]:
            # A generated source has no name here: any output of the target.
            expected.append(label + " *")
        else:
            for f in ccs or hs:
                expected.append("%s %s" % (label, _path_of(f)))
        build = ""
        if r.get("target_compatible_with"):
            build = _build_of(r["name"], r["target_compatible_with"])

        # Header-only libraries all have `srcs = None`: tell them apart by
        # their headers, or only the first of a package is analysed.
        key = str(r.get("srcs")) if r.get("srcs") else "hdrs:" + str(r.get("hdrs"))
        if key in seen:
            continue
        seen[key] = True
        targets.append(_shadow(r, build) if build else ":" + r["name"])
    style_findings(
        name = name,
        targets = targets,
        tidy = tidy,
        sources = sorted(sources.keys()),
        expected = expected,
        testonly = True,
        visibility = ["//tools:__pkg__"],
    )
