# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""apalache_test: one check of the Apalache model checker as a test.

A proof by induction is two of them (formal/README.md, "The proofs by
induction"): one of length 0 from Init, one of length 1 from the invariant.

As in a tlc_test, the checker runs in a build action, whose inputs are the
modules, Apalache and the JDK, and the test judges what it printed. The
action's program is a tlc_test's too: run/TlcRun.java runs any command, and
Apalache's exit statuses 0 (no error) and 12 (a violation) are TLC's. With any
other status the action fails.
"""

load("@rules_java//java/common:java_common.bzl", "java_common")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")
load(":tlc.bzl", "TLC_CLASSES", "TLC_RESOURCE_SETS")

# Both proofs' steps take 5 s and 400 MB with this class's heap (2026-12-28).
_CLASS = "small"

# What stops an Apalache that hangs: run/TlcRun.java needs a bound, since Bazel
# gives an action none.
_SECONDS = 300

_Z3_LIBRARIES = ["libgcc_s.so.1", "libstdc++.so.6"]

def _apalache_test_impl(ctx):
    modules = [ctx.file.spec] + ctx.files.srcs
    workers, xmx, _ = TLC_CLASSES[_CLASS]
    runtime = ctx.attr._jdk[java_common.JavaRuntimeInfo]
    output = ctx.actions.declare_file(ctx.label.name + ".apalache_output")

    # Z3 loads libstdc++ and libgcc_s, which are not to be the host's. They get
    # a directory of their own: beside them in the toolchain's is a C library,
    # which the JDK, started with the host's loader, would load and crash on.
    toolchain = {f.basename: f for f in ctx.files._runtime_libs}
    libraries = []
    for name in _Z3_LIBRARIES:
        library = ctx.actions.declare_file(ctx.label.name + ".lib/" + name)
        ctx.actions.symlink(output = library, target_file = toolchain[name])
        libraries.append(library)

    # TlcRun starts Apalache in OUTPUT.scratch/tlc, from where this leads back
    # to the directory of the action.
    up = "../" * (output.path.count("/") + 2)
    ctx.actions.run(
        executable = runtime.java_executable_exec_path,
        arguments = [
            "-Xmx32m",
            "-XX:+UseSerialGC",
            "-XX:TieredStopAtLevel=1",
            "-cp",
            ctx.file._tlc_run.path,
            "TlcRun",
            "--output=" + output.path,
            "--workers=%d" % workers,
            "--seconds=%d" % _SECONDS,
        ] + ["--input=" + f.path for f in modules] + [
            "--",
            "{root}/" + runtime.java_executable_exec_path,
            "-XX:+UseSerialGC",
            "-Xmx" + xmx,
            "-Xss4m",
            "-Djava.io.tmpdir={tmp}",
            # Where it looks for its settings.
            "-Duser.home={tmp}",
            "-jar",
            "{root}/" + ctx.file._jar.path,
            "check",
            "--out-dir={tmp}/out",
            "--cinit=" + ctx.attr.cinit,
            "--init=" + ctx.attr.init,
            "--inv=" + ctx.attr.inv,
            "--length=%d" % ctx.attr.length,
            ctx.file.spec.basename,
        ],
        env = {"LD_LIBRARY_PATH": up + libraries[0].dirname},
        inputs = depset(
            modules + libraries + [ctx.file._jar, ctx.file._tlc_run],
            transitive = [runtime.files],
        ),
        outputs = [output],
        resource_set = TLC_RESOURCE_SETS[(_CLASS, workers)],
        mnemonic = "Apalache",
        progress_message = "Proving %{label}",
    )
    executable = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = executable,
        target_file = ctx.executable._runner,
        is_executable = True,
    )
    return [
        DefaultInfo(
            executable = executable,
            runfiles = ctx.runfiles(files = [output]).merge(
                ctx.attr._runner[DefaultInfo].default_runfiles,
            ),
        ),
        RunEnvironmentInfo(environment = {
            "APALACHE_EXPECT": "violation" if ctx.attr.expect_violation else "no_error",
            "APALACHE_LENGTH": str(ctx.attr.length),
            "APALACHE_OUTPUT": output.short_path,
        }),
    ]

_apalache_test = rule(
    implementation = _apalache_test_impl,
    test = True,
    doc = "Runs Apalache's bounded check of `spec`; passes iff the outcome " +
          "is the expected one.",
    attrs = {
        "spec": attr.label(
            allow_single_file = [".tla"],
            mandatory = True,
            doc = "The root module.",
        ),
        "srcs": attr.label_list(
            allow_files = [".tla"],
            doc = "The modules `spec` extends, which have types.",
        ),
        "cinit": attr.string(
            mandatory = True,
            doc = "The operator that says which constants are allowed.",
        ),
        "init": attr.string(
            mandatory = True,
            doc = "The operator the first state meets.",
        ),
        "inv": attr.string(mandatory = True, doc = "The invariant."),
        "length": attr.int(
            mandatory = True,
            doc = "How many steps are taken from the first state.",
        ),
        "expect_violation": attr.bool(
            doc = "Apalache must find the invariant violated in the state " +
                  "after the last step, and not before.",
        ),
        "_jar": attr.label(
            default = "@apalache//:lib/apalache.jar",
            allow_single_file = True,
        ),
        "_jdk": attr.label(
            default = "@remotejdk21_linux//:jdk",
            providers = [java_common.JavaRuntimeInfo],
        ),
        "_runner": attr.label(
            default = "//tools:apalache_test_tool",
            executable = True,
            cfg = "target",
        ),
        "_runtime_libs": attr.label(
            default = "@dcfs_llvm//:runtime_libs",
            allow_files = True,
        ),
        "_tlc_run": attr.label(
            default = "//third_party/tlaplus:tlc_run",
            allow_single_file = True,
        ),
    },
)

def apalache_test(name, **kwargs):
    """Runs one check of Apalache; see _apalache_test.

    Args:
      name: the target name.
      **kwargs: _apalache_test's and the test rules' attributes.

    As a tlc_test, it is left out of the sanitizer and coverage builds.
    """
    _apalache_test(
        name = name,
        size = "small",
        timeout = "short",
        target_compatible_with = HOST_ONLY_COMPATIBLE,
        **kwargs
    )
