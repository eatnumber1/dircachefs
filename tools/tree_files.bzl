# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The tracked files a tree check reads, handed to it as declared inputs.

A glob stops at a package boundary, so each package declares its own BUILD
file and its own C and C++ files (`tree_files()`, one line in its BUILD
file), and one filegroup of //tools gathers them: //tools:all_build_files and
//tools:all_cpp_files. A check that reads the tree reads the runfiles of
those and not the real checkout, so Bazel can cache it and a remote
executor can run it. TREE_PACKAGES is the list of packages; the local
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
    "formal",
    "formal/spec_check",
    "man",
    "test/env",
    "test/qemu",
    "test/qemu/cost_attribution",
    "third_party/abseil_tips",
    "third_party/act",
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
    "third_party/llvm",
    "third_party/ltp",
    "third_party/pandoc",
    "third_party/pjdfstest",
    "third_party/pynfs",
    "third_party/pynfs/testonly",
    "third_party/sibylfs",
    "third_party/snapraid",
    "third_party/valgrind",
    "third_party/sqlite_src",
    "third_party/tcl",
    "third_party/tlaplus",
    "third_party/toolchains_llvm",
    "third_party/xfstests",
    "third_party/xfsprogs",
    "tools",
    "tools/agents",
    "tools/badges",
    "tools/dedup",
    "tools/diff_coverage",
    "tools/embeddings",
    "tools/fuse_extract",
    "tools/kernel_bugs",
    "tools/kernel_bugs/btrfs_failed_inode_read",
    "tools/kernel_bugs/ext4_casefold_tune",
    "tools/man",
    "tools/mutation",
    "tools/sbom",
    "tools/style_matchers",
    "tools/warnings",
]

def tree_files():
    """Declares this package's BUILD file and its C and C++ files.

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

TREE_BUILD_FILES = ["//%s:tree_build" % p for p in TREE_PACKAGES]
TREE_CPP_FILES = ["//%s:tree_cpp" % p for p in TREE_PACKAGES]
