# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""with_assertions(name, binary): `binary` built with LLVM's asserts on, in
whatever configuration the rule is used in (a `tools` entry of a genrule is
built in the exec configuration, so it runs on the executor).

The asserts of the analyzer's libraries are decided by NDEBUG at their
compile, which the cc toolchain adds in the opt compilation mode and not in
fastbuild. A tool of a genrule is built in the exec configuration, whose
compilation mode is opt unless a flag of the developer's says otherwise, and
a `-c opt` build sets it as well. The table's rows must come from the build
with the asserts: an engine invariant that a kernel breaks must fail the
build, not go on with a state the engine did not mean to reach. So the
dependency is set to fastbuild by an outgoing transition, which is applied on
top of the exec configuration and keeps its platform: nothing depends on a
command line flag.

How a transition is written is from https://bazel.build/extending/config
("User-defined transitions"; `ctx.attr` of a transitioned attribute is a
list).
"""

def _fastbuild_impl(settings, attr):
    _ignore = (settings, attr)
    return {"//command_line_option:compilation_mode": "fastbuild"}

_fastbuild = transition(
    implementation = _fastbuild_impl,
    inputs = [],
    outputs = ["//command_line_option:compilation_mode"],
)

def _with_assertions_impl(ctx):
    binary = ctx.attr.binary[0]
    return [DefaultInfo(files = binary[DefaultInfo].files)]

with_assertions = rule(
    implementation = _with_assertions_impl,
    attrs = {
        "binary": attr.label(
            cfg = _fastbuild,
            mandatory = True,
            executable = False,
        ),
        "_allowlist_function_transition": attr.label(
            default = "@bazel_tools//tools/allowlists/function_transition_allowlist",
        ),
    },
    doc = "The binary `binary` in fastbuild, with its asserts, in the " +
          "configuration the rule is used in.",
)
