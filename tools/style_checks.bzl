# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""clang-tidy over our C++ with the build's own flags (25.21, F4044).

`style_findings(name, targets)` applies an aspect to each cc_library,
cc_binary and cc_test in `targets` (only those targets, not their deps) and
runs, for every .cc file and for the headers of a target with no .cc file,
clang-tidy with //tools/style_matchers:tidy_config: the checked-in
//:.clang-tidy and, as custom checks (`--experimental-custom-checks`), every
matcher file of //tools/style_matchers:matchers, which a build action turns
into the configuration (//tools/style:tidy_config_maker). One parse serves
the checks and the matchers. It runs as an ordinary Bazel action: the pinned
LLVM (@dcfs_llvm) is the tool, the inputs are the file, its transitive headers and the toolchain's files, and
the flags are the compile action's, from cc_common (the toolchain's flags,
the --copt flags, the rule's copts, includes and defines). So the result is
sandboxed, hermetic and cached per file, and `bazel test --config=fast
//tools:style_checks_test` reruns only what a change touched.

The output is `<package>/_style/<target>/<file>.tidy.txt`;
//tools/style:tidy_output reads it. The actions never fail
on a finding: the test decides, against the allowlist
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
    doc = "The clang-tidy outputs of a target.",
    fields = {"outputs": "depset of File"},
)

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
        # An external repository's headers are -isystem in the build
        # (.bazelrc's external_include_paths feature); here they are -I, as
        # they always were: the matchers read a macro of Abseil's as ours.
        include_directories = depset(
            transitive = [cc_ctx.includes, cc_ctx.external_includes],
        ),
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
    for a file it cannot parse (tools/style/tidy_output.h tells the two apart in the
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
        ctx.rule.files.srcs + hdrs + [ctx.file._tidy_config],
        transitive = [cc_ctx.headers, cc_toolchain.all_files],
    )
    tools = depset(
        [ctx.file._tidy] + ctx.files._runtime,
    )
    flags = compile_flags(ctx, target, cc_toolchain, feature_configuration)

    # The matchers are checks of clang-tidy's (custom-*): "custom" runs only
    # those, which is all the matchers' own fixtures want.
    only_custom = ["--checks=-*,custom-*"] if ctx.attr.tidy == "custom" else []
    outputs = []
    groups = {}
    for source in srcs + headers:
        flags_of_source = ["-x", "c++-header"] + flags if source.extension == "h" else flags
        stem = "_style/%s/%s" % (ctx.label.name, source.short_path)
        tu_outputs = []
        tidy = ctx.actions.declare_file(stem + ".tidy.txt")
        _tidy_action(
            ctx, source, flags_of_source, inputs, tools, tidy,
            ["--config-file", ctx.file._tidy_config,
             "--experimental-custom-checks"] + only_custom,
            "StyleTidy", "clang-tidy")
        outputs.append(tidy)
        tu_outputs.append(tidy)

        # One output group per translation unit, for //tools:style_check:
        # `--output_groups=style_tu@<path>` runs this file's clang-tidy and
        # nothing else of the target.
        groups["style_tu@" + source.short_path] = depset(tu_outputs)

    # Google: a header compiles on its own. The headers of a target that has
    # no source file are parsed by clang-tidy above; each header of one that
    # has is parsed here, as the translation unit it would be alone, by the
    # toolchain's compiler under the same flags (no checks: only the errors
    # that mean it uses what it does not include are read). Asked for by the
    # style lint alone, cached per header, so a build pays nothing.
    if srcs:
        compiler = cc_common.get_tool_for_action(
            feature_configuration = feature_configuration,
            action_name = CPP_COMPILE_ACTION_NAME,
        )
        parse_flags = [f for f in flags if f != "-fcolor-diagnostics"] + [
            "-fno-color-diagnostics",
        ]
        for header in hdrs:
            if header.extension != "h":
                continue
            parsed = ctx.actions.declare_file(
                "_style/%s/%s.parse.txt" % (ctx.label.name, header.short_path),
            )
            ctx.actions.run_shell(
                outputs = [parsed],
                inputs = inputs,
                command = '"$@" > %s 2>&1; echo "status: $?" >> %s; exit 0' % (
                    parsed.path,
                    parsed.path,
                ),
                arguments = [ctx.actions.args()
                    .add(compiler)
                    .add("-fsyntax-only")
                    .add("-x")
                    .add("c++-header")
                    .add_all(parse_flags)
                    .add(header)],
                mnemonic = "StyleParse",
                progress_message = "Parsing %s alone" % header.short_path,
            )
            outputs.append(parsed)
            groups["style_parse@" + header.short_path] = depset([parsed])
    return [StyleInfo(outputs = depset(outputs)), OutputGroupInfo(**groups)]

style_aspect = aspect(
    implementation = _aspect_impl,
    attrs = {
        "tidy": attr.string(values = ["yes", "custom"]),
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
            default = "//tools/style_matchers:tidy_config",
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
        "tidy": attr.string(default = "yes", values = ["yes", "custom"]),
        "expected": attr.string_list(
            doc = "`//pkg:target path` for each file of each C++ target " +
                  "of the package: //tools:style_checks_test fails for " +
                  "one no output covers (25.21).",
        ),
        "sources": attr.label_list(
            allow_files = [".cc", ".h"],
            doc = "Every source and header of the package, for the NOLINT gate (25.30).",
        ),
    },
    doc = "The clang-tidy outputs for each of `targets`, and the sources.",
)

def _build_of(name, compatible):
    """The build a target's `target_compatible_with` holds in: "" for the one
    the checks run in (a plain build, in which every select on the sanitizer
    and coverage settings takes its default arm), else "asan" or "ubsan".

    Args:
      name: the target's name.
      compatible: the target's non-empty `target_compatible_with` as
        existing_rules() returns it: a list, or a select, which prints as
        select({Label("//tools/build_settings:asan_build"): (),
                Label("//conditions:default"): (...)}). Only a select()
        one of whose arms has an empty value and is keyed
        //conditions:default (the plain build), @platforms//cpu:x86_64 (the
        CPU the checks run on; an arm for it decides before the default
        arm, so one that is incompatible there leaves no plain build),
        //tools/build_settings:asan_build or
        //tools/build_settings:ubsan_build is accepted: a list, or a select with no
        such arm, fails the loading of the package. An absent or empty
        attribute is not passed here: the target is analysed as it is.
    """
    text = str(compatible)
    if not text.startswith("select("):
        fail(style_constraint_refusal(name, text))
    builds = _builds_of(text)
    if not builds:
        fail(style_build_refusal(name, text))
    return builds[0]

# The builds style_findings knows, in the order it prefers them: the plain
# build on x86-64, and the sanitizers'. What each setting says in each (the
# builds are exclusive; the checks run on x86-64).
_BUILDS = ("", "asan", "ubsan", "msan", "tsan")

def _printed(label):
    """`label` as a select's str() names it: the main repository has no @@."""
    text = str(label)
    return text.removeprefix("@@") if text.startswith("@@//") else text

# By the labels' names as this build has them: they differ where another module
# is the root.
_SETTINGS = {
    str(Label("@platforms//cpu:x86_64")): _BUILDS,
    _printed(Label("//tools/build_settings:plain_build")): ("",),
    _printed(Label("//tools/build_settings:asan_build")): ("asan",),
    _printed(Label("//tools/build_settings:ubsan_build")): ("ubsan",),
    _printed(Label("//tools/build_settings:msan_build")): ("msan",),
    _printed(Label("//tools/build_settings:tsan_build")): ("tsan",),
}

def _term_holds_in(term, build):
    """Whether one select, as str() prints it, is compatible in `build`: the
    arm that build takes has no constraint (an empty value) or none is taken
    by a select with no default arm, which Bazel refuses. A key this knows
    nothing of (coverage_build) is false, and two keys that are true at once
    are no arm."""
    arms = term.removeprefix("select({").removesuffix("})").split("): ")
    keys = [arm.split('"')[-2] for arm in arms[:-1]]
    empty = [arms[i + 1].startswith("()") for i in range(len(keys))]
    taken = [
        i
        for i, key in enumerate(keys)
        if key != "//conditions:default" and build in _SETTINGS.get(key, ())
    ]
    if len(taken) > 1:
        return False
    if taken:
        return empty[taken[0]]
    return "//conditions:default" in keys and empty[keys.index("//conditions:default")]

def _builds_of(text):
    """The builds `text`, a target_compatible_with as str() prints it (a
    select, or a sum of selects, each list a select over //conditions:default
    and an empty one among them), holds in: a sum holds in a build only if
    every term does, the first being the one the checks analyse the target
    in. An empty list when it holds in none."""
    terms = text.split(" + ")
    return [
        build
        for build in _BUILDS
        if all([_term_holds_in(term, build) for term in terms])
    ]

# For tools/refusals_test.bzl.
style_builds_of = _builds_of

# What --config=asan and --config=ubsan (.bazelrc) pass the compiler: the
# `build:asan --copt` and `build:ubsan --copt` lines, in order.
# //tools/style:sanitizer_flags_test fails if this drifts from .bazelrc.
_SANITIZER_COPTS = {
    "asan": [
        "-fsanitize=address",
        "-DADDRESS_SANITIZER",
        "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
        "-O1",
        "-g",
        "-fno-omit-frame-pointer",
    ],
    "ubsan": [
        "-fsanitize=undefined",
        "-fsanitize=vptr",
        "-fsanitize=nullability",
        "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
        "-fno-sanitize-recover=all",
        "-O1",
        "-g",
        "-fno-omit-frame-pointer",
    ],
    # The `build:msan --copt` lines (that test checks all four).
    "msan": [
        "-fsanitize=memory",
        "-fsanitize-memory-track-origins=2",
        "-DMEMORY_SANITIZER",
        "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
        "-O1",
        "-g",
        "-fno-omit-frame-pointer",
    ],
    "tsan": [
        "-fsanitize=thread",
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
    # refuses address with memory or thread): the checks run in the plain build.
    cc_library(
        name = name,
        testonly = True,
        target_compatible_with = select({
            Label("//tools/build_settings:msan_build"): ["@platforms//:incompatible"],
            Label("//tools/build_settings:tsan_build"): ["@platforms//:incompatible"],
            Label("//tools/build_settings:asan_build"): (
                ["@platforms//:incompatible"] if build in ("msan", "tsan") else []
            ),
            Label("//tools/build_settings:ubsan_build"): (
                ["@platforms//:incompatible"] if build in ("msan", "tsan") else []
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

def _planted_alone(r, plants):
    """Whether every source of the target `r` is one of `plants`, the names of
    the package's plant_source targets, and no header of it is the package's."""
    own_headers = [
        h
        for h in r.get("hdrs") or []
        if not h.startswith(("//", "@"))
    ]
    srcs = r.get("srcs") or []
    planted = [s for s in srcs if s.removeprefix(":") in plants]
    return bool(srcs) and not own_headers and planted == list(srcs)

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

    - a target with neither `srcs` nor `hdrs`: //tools:style_checks_test reads
      this rule's outputs, so it links its test from a library that is
      analysed here;
    - a target whose only sources are copies with a planted defect
      (plant_source, @bedrock//bedrock/proof:verdict_test.bzl): the source is analysed
      where it is built, and a finding in what the plant changes has no reader
      (//tools:proof_libraries_test);
    - a target with the same `srcs` (the same `hdrs`, if it has no `srcs`)
      as an earlier one (tools/style_checks_test.cc checks the outputs cover
      its files): the fault-injection variants of a test build one
      source against different deps, and
      analysing it again would repeat the findings at the cost of minutes
      (dir_cache_fs_test.cc is 7800 lines, built into four targets).

    Args:
      name: the target's name.
      tidy: "yes" runs every check, "custom" only the matchers (custom-*).
    """
    seen = {}
    targets = []
    sources = {}
    expected = []
    rules = native.existing_rules().values()
    plants = {r["name"]: True for r in rules if r["kind"] == "plant_source"}
    for r in rules:
        if r["kind"] not in _KINDS:
            continue
        if not r.get("srcs") and not r.get("hdrs"):
            continue
        if _planted_alone(r, plants):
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

        # Header-only libraries all have `srcs = None`: tell them apart by
        # their headers, or only the first of a package is analysed.
        key = str(r.get("srcs")) if r.get("srcs") else "hdrs:" + str(r.get("hdrs"))
        if key in seen:
            continue
        seen[key] = True

        # Only a target that is analysed needs a build it holds in: one left
        # out above (the same sources as an earlier one) never is.
        build = ""
        if r.get("target_compatible_with"):
            build = _build_of(r["name"], r["target_compatible_with"])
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
