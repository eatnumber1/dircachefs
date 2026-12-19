# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""staged_test: a test run by //tools:stage, with no --run_under.

The test's executable is the launcher, and the test it runs is its argument:
what `bazel test --run_under=//tools:stage` does for every test, for the one
test that says what CI's sandbox gives it (tools/README.md, "stage").
"""

def _staged_test_impl(ctx):
    launcher = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = launcher,
        target_file = ctx.executable._launcher,
        is_executable = True,
    )
    runfiles = ctx.runfiles(files = [ctx.executable.test]).merge_all([
        ctx.attr._launcher[DefaultInfo].default_runfiles,
        ctx.attr.test[DefaultInfo].default_runfiles,
    ])
    return [DefaultInfo(executable = launcher, runfiles = runfiles)]

_staged_test = rule(
    implementation = _staged_test_impl,
    test = True,
    attrs = {
        "data": attr.label_list(allow_files = True),
        "test": attr.label(executable = True, cfg = "target", mandatory = True),
        "_launcher": attr.label(
            default = "//tools:stage",
            executable = True,
            cfg = "target",
        ),
        # What a test rule needs for `bazel coverage` to gather the .dat files
        # of a test (host_sh.bzl says why).
        "_lcov_merger": attr.label(
            default = configuration_field(
                fragment = "coverage",
                name = "output_generator",
            ),
            executable = True,
            cfg = "exec",
        ),
        "_collect_cc_coverage": attr.label(
            default = "@bazel_tools//tools/test:collect_cc_coverage",
            executable = True,
            cfg = "exec",
        ),
    },
)

def staged_test(name, test, **kwargs):
    """A test that is `test` run by //tools:stage.

    Args:
      name: the test's name.
      test: the executable to run, its label.
      **kwargs: the rest of a test's attributes (size, timeout, ...).
    """
    _staged_test(
        name = name,
        test = test,
        # `data` makes the label a prerequisite that $(rootpath) may name.
        data = [test],
        args = ["$(rootpath %s)" % test],
        **kwargs
    )
