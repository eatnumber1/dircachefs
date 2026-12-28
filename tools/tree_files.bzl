# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The tracked files a tree check reads, handed to it as declared inputs.

//tools:repo_shape_test gets the content of the CONTENT_FILES kinds below and
the names of the LEFT_OUT_FILES kinds (a manifest), nothing else.

A glob stops at a package boundary, so each package declares its own BUILD
file, its own Bazel files and its own C and C++ files (`tree_files()`, one
line in its BUILD file), and one filegroup of //tools gathers each kind:
//tools:all_build_files, //tools:all_bazel_files and //tools:all_cpp_files. A
check that reads the tree reads the runfiles of those and not the real
checkout, so Bazel can cache it and a remote executor can run it.
TREE_PACKAGES is the list of packages; the local
//tools:tree_files_test fails when it differs from `git ls-files`, or when a
glob holds a file git does not track.

In a dirty lane, an untracked .cc, .h or .c in a package directory, or an
editor swap file under docs/rules/, becomes a declared input, so
//tools:tree_files_test fails with "declared and not tracked" until the file
is removed or tracked. Commits are unaffected.
"""

# Every package with a BUILD.bazel file ("" is the root package).
TREE_PACKAGES = [
    "",
    "bench",
    "dcfs",
    "dcfs/testonly",
    "docs/plan/followups",
    "examples/loopback",
    "formal",
    "formal/spec_check",
    "man",
    "test/env",
    "test/qemu",
    "third_party/abseil_tips",
    "third_party/act",
    "third_party/buildifier",
    "third_party/buildozer",
    "third_party/cthon04",
    "third_party/debian",
    "third_party/debian_cloud",
    "third_party/e2fsprogs",
    "third_party/google_styleguide",
    "third_party/libcxx_msan",
    "third_party/liburing",
    "third_party/linux",
    "third_party/linux_uapi",
    "third_party/lkl",
    "third_party/llvm",
    "third_party/ltp",
    "third_party/pandoc",
    "third_party/pjdfstest",
    "third_party/pynfs",
    "third_party/pynfs/testonly",
    "third_party/sibylfs",
    "third_party/siphash",
    "third_party/snapraid",
    "third_party/valgrind",
    "third_party/sqlite_src",
    "third_party/tcl",
    "third_party/tlaplus",
    "third_party/xfstests",
    "third_party/xfsprogs",
    "tools",
    "tools/agents",
    "tools/badges",
    "tools/base",
    "tools/ci_workflow",
    "tools/dedup",
    "tools/diff_coverage",
    "tools/helpers",
    "tools/kernel_bugs",
    "tools/kernel_bugs/btrfs_failed_inode_read",
    "tools/kernel_bugs/ext4_casefold_tune",
    "tools/kernel_proof",
    "tools/licence_use",
    "tools/parser_proof",
    "tools/mutation",
    "tools/release",
    "tools/repo_shape",
    "tools/sbom",
    "tools/sqlite_proof",
    "tools/style",
    "tools/warnings",
]

# The kinds of file the checks read, as patterns of a file's basename: `*.md`
# is an ending, `init` an exact name. CONTENT_FILES are staged for the test
# (opened by a check of repo_shape, or whose name its code selects by); every
# other tracked file is of a LEFT_OUT_FILES kind, whose name the checks see
# (comment_names, repo_line_citations and the rest take names) and whose
# content none opens: captures (.log, .out, .jsonl), fixtures, pins. A
# pattern here never matches a file git may not track: no .env, .pem or .key
# (a new kind is added here on purpose, or its file is not tracked), and
# user.bazelrc is no `.bazelrc`.
CONTENT_FILES = [
    "*.backing_divergences",
    "*.backing_failures",
    "*.bazel",
    "*.bzl",
    "*.c",
    "*.cc",
    "*.excluded",
    "*.expected",
    "*.expected_divergences",
    "*.expected_failures",
    "*.h",
    "*.java",
    "*.lock",
    "*.md",
    "*.notrun",
    "*.py",
    "*.sh",
    "*.slow",
    "*.sql",
    "*.tla",
    "*.tpl",
    "*.tsv",
    "*.txt",
    "*.yaml",
    "*.yml",
    ".bazelrc",
    ".clang-format",
    ".clang-tidy",
    ".mergify.yml",
    "BUILD.ltp",
    "init",
    "mke2fs.conf",
    "pins.json",
    "pjdfstest.checks",
    "pjdfstest.shards",
    "sync_point.golden",
    "syscall_traces_create.golden",
    "weakens.conf",
    "xfstests.skipped_reasons",
]

LEFT_OUT_FILES = [
    "*.BUILD",
    "*.abseil_tips",
    "*.act",
    "*.cfg",
    "*.checker",
    "*.config",
    "*.cpp",
    "*.cthon04",
    "*.diff",
    "*.golden",
    "*.google_styleguide",
    "*.header",
    "*.history",
    "*.in",
    "*.inc",
    "*.json",
    "*.jsonc",
    "*.jsonl",
    "*.lcov",
    "*.log",
    "*.out",
    "*.pandoc",
    "*.patch",
    "*.pjdfstest",
    "*.proftext",
    "*.pynfs",
    "*.query",
    "*.siphash",
    "*.snapraid",
    "*.sqlite_src",
    "*.src",
    "*.tcl",
    "*.toml",
    "*.valgrind",
    "*.xfsprogs",
    "*.xfstests",
    ".bazelignore",
    ".bazelversion",
    ".git-blame-ignore-revs",
    ".gitignore",
    "LICENSE",
    "commit-msg",
    "reference-transaction",
]

# The root package's directories that are not packages; its own files are
# the patterns above at the root. A glob of the root would follow the
# bazel-* links and enter lanes/ and .review/ (.bazelignore).
ROOT_DIRECTORIES = [".claude/agents", ".github", ".opencode/agents", "docs"]

# The two tracked files beside them, by name: .claude/ also holds what is
# private to a checkout (settings.local.json, scheduled_tasks.lock).
ROOT_NAMES = [".claude/settings.json", ".opencode/opencode.jsonc"]

# What Python and an editor write beside a source, which git ignores.
IGNORED = ["**/__pycache__/**", "**/*.swp", "**/*.swo", "*.local.md"]

# Where agents put captures (logs, a build's output) before anyone has read
# them for a credential: of a file there, whatever its kind, only the name
# goes to an executor, but for the notes and scripts themselves.
NOTES = "docs/plan/notes"

def _captures():
    """The globs of what NOTES holds besides notes and scripts."""
    if native.package_name() != "":
        return []
    kinds = [p for p in CONTENT_FILES if p not in ("*.md", "*.py")]
    return ["%s/**/%s" % (NOTES, p) for p in kinds]

def _globs(patterns):
    """The globs of `patterns` in the package, with the root's files too."""
    if native.package_name() == "":
        found = [d + "/**/" + p for d in ROOT_DIRECTORIES for p in patterns]
        return found + patterns
    return ["**/" + p for p in patterns]

def tree_files():
    """Declares the BUILD, Bazel, C and C++ files of the package, and the rest.

    Only these patterns: a glob sees the file system and not git, and
    //tools:tree_files_test compares what they find with `git ls-files`.
    """
    native.filegroup(
        name = "tree_build",
        srcs = ["BUILD.bazel"],
        testonly = True,  # a package of testonly rules makes them so
        visibility = ["//tools:__subpackages__"],
    )
    native.filegroup(
        name = "tree_bazel",
        # What //tools:format gives to buildifier. In the root package too, for
        # a pattern without ** follows no link.
        srcs = native.glob(
            [
                ("" if native.package_name() == "" else "**/") + kind
                for kind in ["*.bazel", "*.bzl", "*.BUILD", "BUILD.*"]
            ],
            allow_empty = True,
        ),
        testonly = True,
        visibility = ["//tools:__subpackages__"],
    )
    native.filegroup(
        name = "tree_cpp",
        # The root package holds no C or C++ file of its own, and a glob
        # there would follow the bazel-* links into the output tree.
        srcs = [] if native.package_name() == "" else native.glob(
            ["**/*.cc", "**/*.h", "**/*.c"],
            allow_empty = True,
        ),
        testonly = True,
        visibility = ["//tools:__subpackages__"],
    )
    native.filegroup(
        name = "tree_all",
        # The files of the package's CONTENT_FILES kinds, a subpackage's
        # excepted (its own group has them): what a check that walks the
        # tree opens.
        srcs = native.glob(
            _globs(CONTENT_FILES),
            exclude = IGNORED + _captures(),
            allow_empty = True,
        ),
        testonly = True,
        visibility = ["//tools:__subpackages__"],
    )
    tree_names(
        name = "tree_names",
        # The names of every file of a kind of either list: no content.
        names = native.glob(
            _globs(CONTENT_FILES + LEFT_OUT_FILES) +
            (ROOT_NAMES if native.package_name() == "" else []),
            exclude = IGNORED,
            allow_empty = True,
        ),
        testonly = True,
        visibility = ["//tools:__subpackages__"],
    )

TreeNames = provider(fields = {"names": "the paths, from the root"})

def _tree_names_impl(ctx):
    package = ctx.label.package
    prefix = package + "/" if package else ""
    return [TreeNames(names = [prefix + n for n in ctx.attr.names])]

tree_names = rule(
    implementation = _tree_names_impl,
    doc = "File names of this package, as strings: no file is an input.",
    attrs = {"names": attr.string_list()},
)

def _tree_manifest_impl(ctx):
    files = depset(transitive = [s.files for s in ctx.attr.srcs])
    paths = [f.short_path for f in files.to_list()]
    names = [n for d in ctx.attr.names for n in d[TreeNames].names]
    manifest = ctx.outputs.manifest
    ctx.actions.write(manifest, "".join(
        [p + "\n" for p in sorted(depset(paths + names).to_list())],
    ))
    content = ctx.outputs.content
    ctx.actions.write(content, "".join([p + "\n" for p in paths]))
    return [DefaultInfo(
        files = depset([manifest]),
        runfiles = ctx.runfiles(
            files = [manifest, content],
            transitive_files = files,
        ),
    )]

tree_manifest = rule(
    implementation = _tree_manifest_impl,
    doc = """Two lists: every name (`<name>.txt`: the paths of `srcs`, which
    are the runfiles, and the `names` of tree_names) and the content paths
    (`<name>_content.txt`: `srcs` only).""",
    attrs = {
        "srcs": attr.label_list(allow_files = True),
        "names": attr.label_list(providers = [TreeNames]),
    },
    outputs = {
        "content": "%{name}_content.txt",
        "manifest": "%{name}.txt",
    },
)

TREE_BUILD_FILES = ["//%s:tree_build" % p for p in TREE_PACKAGES]
TREE_BAZEL_FILES = ["//%s:tree_bazel" % p for p in TREE_PACKAGES]
TREE_CPP_FILES = ["//%s:tree_cpp" % p for p in TREE_PACKAGES]
TREE_ALL_FILES = ["//%s:tree_all" % p for p in TREE_PACKAGES]
TREE_NAMES = ["//%s:tree_names" % p for p in TREE_PACKAGES]
