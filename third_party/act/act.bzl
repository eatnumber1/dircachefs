# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The rule of //third_party/act: nektos/act with this repository's settings."""

def _runfile(file):
    """The name of a file in the runfiles tree and in their manifest."""
    if file.short_path.startswith("../"):
        return file.short_path[len("../"):]
    return "_main/" + file.short_path

def _act_launcher_impl(ctx):
    # What tools/act_launcher_main.cc reads, beside the program and named after
    # it: where its runfiles are, which a caller of bazel-bin/ does not say.
    options = ctx.actions.declare_file(ctx.label.name + ".options")
    ctx.actions.write(options, "\n".join([
        "act=" + _runfile(ctx.file.act),
        "image_file=" + _runfile(ctx.file.image_file),
    ]) + "\n")
    executable = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = executable,
        target_file = ctx.executable._launcher,
        is_executable = True,
    )
    runfiles = ctx.runfiles(
        files = [ctx.file.act, ctx.file.image_file, options],
    ).merge(ctx.attr._launcher[DefaultInfo].default_runfiles)
    return [DefaultInfo(executable = executable, runfiles = runfiles)]

act_launcher = rule(
    implementation = _act_launcher_impl,
    executable = True,
    doc = "Runs `act` with the runner image that `image_file` names.",
    attrs = {
        "act": attr.label(allow_single_file = True, mandatory = True),
        "image_file": attr.label(allow_single_file = True, mandatory = True),
        "_launcher": attr.label(
            default = "//tools:act_launcher_tool",
            executable = True,
            cfg = "target",
        ),
    },
)
