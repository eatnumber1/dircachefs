# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Debian packages as a tree artifact, and wrappers that run its programs.

    debian_tree(
        name = "trixie_host_tree",
        debs = ["@trixie_host//e2fsprogs:data", ...],
    )
    debian_tool(
        name = "mke2fs",
        tree = ":trixie_host_tree",
        path = "usr/sbin/mke2fs",
    )

The debs come from rules_distroless (MODULE.bazel, `apt.install`), pinned to a
snapshot.debian.org run; README.md has the sets and the bump. A tree holds the
files of exactly the packages named: `:flat` is not used, because it holds
everything a package depends on (xfsprogs depends on python3, which no tool
here uses).

debian_tree unpacks the data tars with `tar`, leaving out the `exclude`
prefixes, and then runs tree_links over the result (tree_links.h: absolute
symlinks into the tree made relative, links to nothing and empty directories
dropped, and what it did listed in the `report` output group). There are no
merged-usr links.

debian_tool is a program that runs one program of the tree on a host whose
glibc differs from the tree's (the host and the executors have 2.39, trixie
has 2.41) through the tree's own loader, the shape of third_party/alpine's
wrappers (debian_exec.cc has the command line). It is debian_exec under the
tool's name with a `NAME.cfg` beside it. A library missing from the tree is
taken from the host silently, so closure_check.h checks every wrapped program.
"""

# Left out of every tree: documentation and translations, which no tool here
# reads, and the merged-usr links base-files carries (/bin, /sbin, /lib,
# /lib64), which a consumer of a tree artifact gets expanded into copies; a
# guest image makes them itself (F1338 S0, M7).
DEFAULT_EXCLUDES = [
    "bin",
    "lib",
    "lib64",
    "sbin",
    "usr/share/doc",
    "usr/share/info",
    "usr/share/lintian",
    "usr/share/locale",
    "usr/share/man",
]

_UNPACK = """\
set -eu
out=$1
report=$2
tree_links=$3
shift 3
mkdir -p "$out"
for data in "$@"; do
  tar -xf "$data" -C "$out" --no-same-owner --no-same-permissions \\
    --anchored $EXCLUDES
done
chmod -R u+rwX "$out"
"$tree_links" "$out" "$report"
"""

def _tree_impl(ctx):
    out = ctx.actions.declare_directory(ctx.label.name)
    report = ctx.actions.declare_file(ctx.label.name + ".report.txt")
    tars = [f for target in ctx.attr.debs for f in target.files.to_list()]
    args = ctx.actions.args()
    args.add(out.path)
    args.add(report.path)
    args.add(ctx.executable._tree_links)
    args.add_all(tars)
    ctx.actions.run_shell(
        command = _UNPACK,
        arguments = [args],
        env = {"EXCLUDES": " ".join(["--exclude=./" + p for p in ctx.attr.exclude])},
        inputs = tars,
        outputs = [out, report],
        tools = [ctx.executable._tree_links],
        mnemonic = "DebianTree",
        progress_message = "Unpacking %s" % ctx.label,
    )
    return [
        DefaultInfo(files = depset([out])),
        OutputGroupInfo(report = depset([report])),
    ]

debian_tree = rule(
    implementation = _tree_impl,
    attrs = {
        "debs": attr.label_list(
            mandatory = True,
            allow_files = True,
            doc = "The packages' data targets (`@set//package:data`), later " +
                  "ones over earlier ones.",
        ),
        "exclude": attr.string_list(
            default = DEFAULT_EXCLUDES,
            doc = "Path prefixes not unpacked.",
        ),
        "_tree_links": attr.label(
            default = "//third_party/debian:tree_links",
            executable = True,
            cfg = "exec",
        ),
    },
    doc = "Unpacks Debian packages into a tree artifact (no merged-usr).",
)

def _relative(from_dir, to_path):
    """The path from a short_path directory to a short_path."""
    from_parts = [p for p in from_dir.split("/") if p]
    to_parts = [p for p in to_path.split("/") if p]
    common = 0
    for a, b in zip(from_parts, to_parts):
        if a != b:
            break
        common += 1
    return "/".join([".."] * (len(from_parts) - common) + to_parts[common:])

def _tool_impl(ctx):
    tree = ctx.attr.tree[DefaultInfo].files.to_list()[0]
    wrapper = ctx.actions.declare_file(ctx.label.name)
    cfg = ctx.actions.declare_file(ctx.label.name + ".cfg")
    lines = [
        "tree=" + _relative(wrapper.short_path.rpartition("/")[0], tree.short_path),
        "path=" + ctx.attr.path,
        "argv0=" + (ctx.attr.argv0 or ctx.label.name),
    ]
    lines += ["arg=" + a for a in ctx.attr.prefix_args]
    lines += ["env=%s=%s" % (k, v) for k, v in sorted(ctx.attr.env.items())]
    ctx.actions.write(cfg, "".join([line + "\n" for line in lines]))
    ctx.actions.symlink(
        output = wrapper,
        target_file = ctx.executable._exec,
        is_executable = True,
    )
    written = []
    for name, content in sorted(ctx.attr.files.items()):
        file = ctx.actions.declare_file(ctx.label.name + ".d/" + name)
        ctx.actions.write(file, content)
        written.append(file)
    data = [d[DefaultInfo].files.to_list() for d in ctx.attr.siblings]
    return [DefaultInfo(
        executable = wrapper,
        # What a genrule's `tools` carry (no runfiles): the wrapper's own
        # files, beside it (perl.d/DebianConfine.pm).
        files = depset([wrapper, cfg] + written),
        runfiles = ctx.runfiles(
            files = [tree, cfg, ctx.executable._exec] + written +
                    [f for fs in data for f in fs],
        ).merge_all([d[DefaultInfo].default_runfiles for d in ctx.attr.siblings]),
    )]

debian_tool = rule(
    implementation = _tool_impl,
    attrs = {
        "argv0": attr.string(
            doc = "The program's argv[0] (default: the rule's name): " +
                  "mke2fs makes ext4 when run as mkfs.ext4.",
        ),
        "files": attr.string_dict(
            doc = "Files written to NAME.d/ beside the wrapper: {name: " +
                  "contents}.",
        ),
        "siblings": attr.label_list(
            doc = "Other debian_tools this one runs by their path in its " +
                  "own directory ({bin}/NAME).",
        ),
        "env": attr.string_dict(
            doc = "Environment variables set; {root} is the tree, {bin} " +
                  "the directory of the wrapper.",
        ),
        "path": attr.string(
            mandatory = True,
            doc = "The program in the tree, e.g. usr/sbin/mke2fs.",
        ),
        "prefix_args": attr.string_list(
            doc = "Arguments put before the caller's; {root} is the tree, " +
                  "{bin} the directory of the wrapper.",
        ),
        "tree": attr.label(
            mandatory = True,
            providers = [DefaultInfo],
            doc = "The debian_tree.",
        ),
        "_exec": attr.label(
            default = "//third_party/debian:debian_exec",
            executable = True,
            cfg = "target",
        ),
    },
    executable = True,
    doc = "Runs a program of a debian_tree through the tree's glibc loader.",
)

def _file_impl(ctx):
    tree = ctx.attr.tree[DefaultInfo].files.to_list()[0]
    out = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.run_shell(
        command = 'cp "$1/$2" "$3"',
        arguments = [tree.path, ctx.attr.path, out.path],
        inputs = [tree],
        outputs = [out],
        mnemonic = "DebianFile",
        progress_message = "Taking %s of %s" % (ctx.attr.path, ctx.attr.tree.label),
    )
    return [DefaultInfo(files = depset([out]))]

debian_file = rule(
    implementation = _file_impl,
    attrs = {
        "path": attr.string(
            mandatory = True,
            doc = "The file in the tree, e.g. usr/bin/busybox.",
        ),
        "tree": attr.label(
            mandatory = True,
            providers = [DefaultInfo],
            doc = "The debian_tree.",
        ),
    },
    doc = "One file of a debian_tree as a target of its own (a consumer " +
          "that takes a file, not a directory, as busybox and the qboot " +
          "ROM are).",
)
