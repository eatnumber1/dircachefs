# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The style checks over some files or targets, for the inner loop.

`bazel run //tools:style_check -- dcfs/backing.cc dcfs/backing.h //dcfs:status`

(`style_check.py gen-config OUT TIDY QUERY...` is the other mode: the build
action of //tools/style_matchers:tidy_config.)

//tools:style_checks_test judges every translation unit of the repository,
which costs minutes when uncached. This runs clang-tidy (the matchers are its
custom checks) on the named translation units only, with the same aspect
(tools/style_checks.bzl, so the same flags, tools and cache), the same
tools/style_checks_allow.txt and the same .clang-tidy, and judges them with
style_checks.run_scoped. A file that passes here passes the repo-wide test,
except for the two things a subset of the outputs cannot answer (see
run_scoped). Run the repo-wide test once before you report.

An argument is a workspace path of a .cc or .h file, or an absolute label of
a cc_library, cc_binary or cc_test. A .cc file runs its own translation unit
and is judged alone; a header runs the translation units of its target and is
judged alone; a target runs all of its translation units and judges every
file it lists. Nothing is found by guessing: `bazel query` says which target
lists a file.
"""

import collections
import os
import subprocess
import sys

import style_checks

ASPECT = "//tools:style_checks.bzl%style_aspect"
GROUP = "style_tu@"
CC_RULES = 'kind("cc_(library|binary|test) rule", %s)'

Unit = collections.namedtuple("Unit", "label path")
Plan = collections.namedtuple("Plan", "targets units scope groups")


def label_path(label):
    """The workspace path of `//pkg:file`, or None for another repository."""
    if not label.startswith("//"):
        return None
    package, _, name = label[2:].partition(":")
    return package + "/" + name if package else name


def label_of(workspace, path):
    """`//pkg:file` for a workspace path: pkg is the nearest directory above
    the file with a BUILD file."""
    package = os.path.dirname(path)
    while not any(os.path.exists(os.path.join(workspace, package, name))
                  for name in ("BUILD.bazel", "BUILD")):
        if not package:
            raise ValueError("%s: no BUILD file above it" % path)
        package = os.path.dirname(package)
    return "//%s:%s" % (package, os.path.relpath(path, package or "."))


def translation_units(srcs, hdrs):
    """The files the aspect analyses for a target: its .cc sources, or its
    headers if it has none (tools/style_checks.bzl, _aspect_impl)."""
    return [p for p in srcs if p.endswith(".cc")] or [
        p for p in hdrs if p.endswith(".h")]


def plan(args, workspace, query):
    """The targets to build, translation units to run and files to judge.

    `query(expression)` is the labels `bazel query` gives for an expression.
    """
    if not args:
        raise ValueError("usage: style_check FILE_OR_TARGET...")
    targets, units, scope = [], [], set()
    for arg in args:
        if arg.startswith("//"):
            owners = query(CC_RULES % arg)
            if not owners:
                raise ValueError("%s: no C++ target of that name" % arg)
            whole_target = True
        else:
            if not os.path.isfile(os.path.join(workspace, arg)):
                raise ValueError("%s: not a file in the workspace" % arg)
            owners = query(CC_RULES % (
                "same_pkg_direct_rdeps(%s)" % label_of(workspace, arg)))
            if not owners:
                raise ValueError(
                    "%s: no C++ target lists it in srcs or hdrs" % arg)
            whole_target = False
        # A file listed by several targets (a test built with fault
        # injection variants) gives the same findings from each.
        target = sorted(owners)[0]
        srcs = [label_path(label)
                for label in query("labels(srcs, %s)" % target)]
        hdrs = [label_path(label)
                for label in query("labels(hdrs, %s)" % target)]
        srcs = [p for p in srcs if p]
        hdrs = [p for p in hdrs if p]
        tus = translation_units(srcs, hdrs)
        if whole_target:
            to_run, judged = tus, {p for p in srcs + hdrs
                                   if p.endswith((".cc", ".h"))}
        else:
            to_run, judged = [arg] if arg in tus else tus, {arg}
        if target not in targets:
            targets.append(target)
        for path in to_run:
            if Unit(target, path) not in units:
                units.append(Unit(target, path))
        scope |= judged
    return Plan(targets, units, scope, [GROUP + unit.path for unit in units])


def build_command(plan_):
    """The arguments of the `bazel build` that runs the aspect's two tools on
    the units. This tool reads what it makes, which .bazelrc would leave on
    BuildBuddy."""
    return (["build", "--remote_download_outputs=toplevel",
             "--aspects=" + ASPECT,
             "--aspects_parameters=tidy=yes",
             "--output_groups=" + ",".join(plan_.groups)] + plan_.targets)


def output_paths(bin_dir, units):
    """Where the aspect declares the tidy output of each unit."""
    paths = []
    for unit in units:
        package, _, name = unit.label[2:].partition(":")
        stem = os.path.join(bin_dir, package, "_style", name, unit.path)
        paths.append(stem + ".tidy.txt")
    return paths


def bazel(workspace, args, check):
    """Runs the Bazel command `args` in the workspace through its gate,
    tools/agents/bazel_gate.py, so that its disk check and signal
    forwarding apply as to any other client (tools/agents/README.md,
    "bazel_gate"). Returns its standard output, if `check`
    captures it; a nonzero status, the gate's own included, is a ValueError."""
    gate = os.path.join(workspace, "tools", "agents", "bazel_gate.py")
    result = subprocess.run(["python3", "-I", gate, "bazel"] + args,
                            cwd=workspace, check=False,
                            capture_output=check, text=True)
    if result.returncode != 0:
        raise ValueError("bazel %s exited %d: %s" % (
            args[0], result.returncode, result.stderr or ""))
    return result.stdout


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def main(argv):
    if argv[:1] == ["gen-config"]:
        # The other mode: the build action that makes the configuration the
        # style actions run clang-tidy with (tidy_config of style_matchers).
        return style_checks.gen_config_main(argv[1:])
    workspace = os.environ.get("BUILD_WORKSPACE_DIRECTORY")
    if not workspace:
        sys.exit("style_check: run it with `bazel run //tools:style_check`")
    cwd = os.environ.get("BUILD_WORKING_DIRECTORY", workspace)
    args = [a if a.startswith("//") else
            os.path.relpath(os.path.join(cwd, a), workspace) for a in argv]

    def query(expression):
        return bazel(workspace, ["query", "--output=label", expression],
                     True).split()

    try:
        plan_ = plan(args, workspace, query)
        bazel(workspace, build_command(plan_), False)
        bin_dir = bazel(workspace, ["info", "bazel-bin"], True).strip()
    except ValueError as e:
        sys.exit("style_check: %s" % e)
    sources = {path: read(os.path.join(workspace, path))
               for path in plan_.scope
               if os.path.isfile(os.path.join(workspace, path))}
    problems = style_checks.run_scoped(
        output_paths(bin_dir, plan_.units), plan_.scope,
        read(os.path.join(workspace, "tools", "style_checks_allow.txt")),
        read(os.path.join(workspace, ".clang-tidy")), sources,
        read(os.path.join(workspace, "tools", "thin_syscall_twin_sites.txt")),
        read(os.path.join(workspace, "tools", "unordered_walk_sites.txt")),
        read(os.path.join(workspace, "tools", "approved_macros.txt")))
    for problem in problems:
        print(problem, file=sys.stderr)
    print("style_check: %d translation unit(s), %d file(s) judged, %d "
          "problem(s)" % (len(plan_.units), len(plan_.scope), len(problems)))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
