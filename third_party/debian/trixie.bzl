# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The trixie host tools: what each debian_tool of the host trees runs.

Each wrapper is a path in the tree, plus the settings of the tools that need
them (QEMU's data directories, perl's modules). S1 of F1338
(docs/plan/notes/F1338-guest-distro/plan-2026-12-15.md); S2b moved the kernel
builds (third_party/linux/linux.bzl) to the kbuild tools.
"""

load(":debian.bzl", "debian_tool")

# The tools of the kernel builds (third_party/linux/linux.bzl `_USED`, and
# qemu_kernel.bzl's dd, diff and install), at their Debian paths; they run from
# trixie_host_tree.
_KBUILD = [
    "ar",
    "as",
    "basename",
    "bc",
    "bison",
    "cat",
    "chmod",
    "cmp",
    "cp",
    "cut",
    "date",
    "dd",
    "diff",
    "dirname",
    "echo",
    "env",
    "expr",
    "false",
    "find",
    "flex",
    "getconf",
    "grep",
    "gzip",
    "head",
    "install",
    "ld",
    "ln",
    "ls",
    "m4",
    "make",
    "mkdir",
    "mktemp",
    "mv",
    "nm",
    "nproc",
    "objcopy",
    "patch",
    "perl",
    "printf",
    "readlink",
    "rm",
    "rmdir",
    "sed",
    "sha1sum",
    "sort",
    "tail",
    "tar",
    "tee",
    "test",
    "touch",
    "tr",
    "true",
    "uname",
    "uniq",
    "wc",
    "xargs",
    "xz",
]

# The rest of the kernel builds' tools, by the name each is run as.
_KBUILD_OTHERS = {
    "awk": "usr/bin/gawk",
    "gawk": "usr/bin/gawk",
    "pahole": "usr/bin/pahole",
    "patchelf": "usr/bin/patchelf",
}

# What tests and image builders run, from trixie_test_tree.
_TEST = {
    "btrfs": "usr/bin/btrfs",
    "busybox": "usr/bin/busybox",
    "debugfs": "usr/sbin/debugfs",
    "dumpe2fs": "usr/sbin/dumpe2fs",
    "e2fsck": "usr/sbin/e2fsck",
    "mke2fs": "usr/sbin/mke2fs",
    "mkfs.btrfs": "usr/sbin/mkfs.btrfs",
    "mkfs.xfs": "usr/sbin/mkfs.xfs",
    "qemu-img": "usr/bin/qemu-img",
    "qemu-system-x86_64": "usr/bin/qemu-system-x86_64",
    "xfs_repair": "usr/sbin/xfs_repair",
}

# mke2fs makes ext4 when argv[0] is mkfs.ext4 (M1).
_ARGV0 = {"mkfs.ext4": "mkfs.ext4"}

_PERL_CONFINE = """package DebianConfine;
BEGIN {
    my $root = $ENV{DEBIAN_TREE};
    @INC = grep { index($_, "$root/") == 0 } @INC;
    $^X = $ENV{DEBIAN_PERL};
}
1;
"""

_GAWK = {"env": {
    "AWKLIBPATH": "{root}/usr/lib/x86_64-linux-gnu/gawk",
    "AWKPATH": "{root}/usr/share/awk",
}}

# Programs that read data from a directory their build names under /usr.
_SETTINGS = {
    # One -L per data directory: trixie splits QEMU's firmware over
    # usr/share/qemu (qboot.rom, linuxboot, ...) and usr/share/seabios, and
    # one flag with a colon list does not work on the executor (M1). Debian's
    # QEMU loads the audio, chardev, display and USB backends as modules from
    # the directory named by QEMU_MODULE_DIR.
    "qemu-system-x86_64": {
        "args": [
            "-L",
            "{root}/usr/share/qemu",
            "-L",
            "{root}/usr/share/seabios",
        ],
        "env": {"QEMU_MODULE_DIR": "{root}/usr/lib/x86_64-linux-gnu/qemu"},
    },
    "bison": {"siblings": [":m4"], "env": {
        "BISON_PKGDATADIR": "{root}/usr/share/bison",
        "M4": "{bin}/m4",
    }},
    "flex": {"siblings": [":m4"], "env": {"M4": "{bin}/m4"}},
    # perl's built-in @INC names /etc/perl and /usr/..., which a loader-run
    # perl would read from the host, and $^X is /proc/self/exe, the loader.
    # PERL5LIB gives the tree's directories; DebianConfine (written beside the
    # wrapper, loaded by PERL5OPT) drops every @INC entry outside the tree and
    # makes $^X the wrapper, so system($^X, ...) runs perl again.
    "perl": {
        "env": {
            "DEBIAN_PERL": "{bin}/perl",
            "DEBIAN_TREE": "{root}",
            "PERL5LIB": ":".join([
                "{root}/usr/share/perl/5.40",
                "{root}/usr/lib/x86_64-linux-gnu/perl/5.40",
                "{root}/usr/share/perl5",
                "{root}/usr/lib/x86_64-linux-gnu/perl5/5.40",
                "{root}/usr/lib/x86_64-linux-gnu/perl-base",
            ]),
            "PERL5OPT": "-I{bin}/perl.d -MDebianConfine",
        },
        "files": {"DebianConfine.pm": _PERL_CONFINE},
    },
    # gawk's search paths for @include and -l default to the host's.
    "gawk": _GAWK,
    "awk": _GAWK,
}

# Who may use the kernel builds' tree and the tools that run from it.
KBUILD_USERS = [
    "//third_party/linux:__subpackages__",
    "//third_party/linux_uapi:__pkg__",
    "//tools/kernel_proof:__pkg__",
]

# {wrapper name: path in the tree}, per tree.
_KBUILD_PATHS = dict(_KBUILD_OTHERS, **{n: "usr/bin/" + n for n in _KBUILD})
_TEST_PATHS = dict(_TEST, **{"mkfs.ext4": _TEST["mke2fs"]})

# What @bedrock//test/qemu:host_tools runs of trixie_test_tree, by its applet's name.
TEST_HOST_PROGRAMS = {
    "env": "usr/bin/env",
    "find": "usr/bin/find",
    "sh": "usr/bin/dash",
    "timeout": "usr/bin/timeout",
}

# The distinct programs run from each tree, as tree paths (closure_check).
KBUILD_TOOL_PROGRAMS = sorted({p: None for p in _KBUILD_PATHS.values()})
TEST_TOOL_PROGRAMS = sorted({
    p: None
    for p in _TEST_PATHS.values() + TEST_HOST_PROGRAMS.values()
})

# The kernel builds' python3 (a tree of its own, trixie_python_tree): a tool of
# the kernel build only, which linux.bzl's `_ABSENT` explains. The wrapper
# runs usr/bin/python3.13 as `python3`.
PYTHON_PATH = "usr/bin/python3.13"

# A loader-run python3 takes its prefix from /proc/self/exe, the loader, and
# finds no stdlib; and its search path would name the host's /usr/lib/python3
# and the user's site. PYTHONHOME names the tree's stdlib; PYTHONSAFEPATH and
# PYTHONNOUSERSITE leave out the script's directory (the kernel's scripts
# import nothing of their own) and the user site; no bytecode is written into
# the read-only tree. DebianConfine (sitecustomize, found through PYTHONPATH
# and so before Debian's, which would read /etc/python3.13) drops every
# sys.path entry outside the tree, itself included, and makes sys.executable
# the wrapper, so a script that runs sys.executable runs python3 again.

# This sitecustomize is an interpreter shim like DebianConfine.pm, not a new
# tool of ours: the Python freeze (russ, F187: no new Python files) does not
# apply to it.
_PYTHON_CONFINE = """import os
import sys

_root = os.environ["DEBIAN_TREE"] + "/"
sys.path[:] = [p for p in sys.path if p.startswith(_root)]
sys.executable = os.environ["DEBIAN_PYTHON"]
"""

def trixie_python_tool(tree):
    """Declares the python3 wrapper over `tree`; returns its name."""
    debian_tool(
        name = "python3",
        tree = tree,
        path = PYTHON_PATH,
        env = {
            "DEBIAN_PYTHON": "{bin}/python3",
            "DEBIAN_TREE": "{root}",
            "PYTHONDONTWRITEBYTECODE": "1",
            "PYTHONHOME": "{root}/usr",
            "PYTHONNOUSERSITE": "1",
            "PYTHONPATH": "{bin}/python3.d",
            "PYTHONSAFEPATH": "1",
        },
        files = {"sitecustomize.py": _PYTHON_CONFINE},
        visibility = ["//visibility:public"],
    )
    return "python3"

def trixie_host_tools(kbuild_tree, test_tree):
    """Declares one debian_tool per host tool; returns their names."""
    trees = {name: kbuild_tree for name in _KBUILD_PATHS}
    trees.update({name: test_tree for name in _TEST_PATHS})
    paths = dict(_KBUILD_PATHS, **_TEST_PATHS)
    for name, path in paths.items():
        settings = _SETTINGS.get(name, {})
        debian_tool(
            name = name,
            tree = trees[name],
            path = path,
            argv0 = _ARGV0.get(name, ""),
            prefix_args = settings.get("args", []),
            siblings = settings.get("siblings", []),
            files = settings.get("files", {}),
            env = settings.get("env", {}),
            # A test that ran a kernel build's tool would carry its tree.
            visibility = KBUILD_USERS if name in _KBUILD_PATHS else ["//visibility:public"],
        )
    return sorted(paths)
